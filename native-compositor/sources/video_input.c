#define _POSIX_C_SOURCE 200809L
#include "video_input.h"
#include <gio/gio.h>
#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct VideoInput {
    GSocketConnection *connection;
    GDataInputStream *input;
};

enum { HEADER_LINE_BYTES = 512, HEADER_TOTAL_BYTES = 8192 };

/* Read into fixed storage before accepting a line. GDataInputStream's read_line
 * grows its allocation until a newline, so it must not parse upstream headers.
 * The buffered byte reader keeps the JPEG payload buffered for read_all below.
 * A byte/time budget spans the entire header block, including status/boundary.
 */
static bool timed_header_line(GDataInputStream *input, char line[HEADER_LINE_BYTES],
                        gsize *length, size_t *remaining, gint64 deadline,
                        GError **error, int64_t *started_us) {
    size_t used = 0;
    while (*remaining && g_get_monotonic_time() < deadline) {
        guint8 byte = g_data_input_stream_read_byte(input, NULL, error);
        if (*error) return false;
        // Skip the CRLF left by the previous part. Do not count the time
        // waiting for the next multipart boundary as part of its transfer.
        if (started_us && !*started_us && byte!='\r' && byte!='\n')
            *started_us=g_get_monotonic_time();
        if (started_us && *started_us && g_get_monotonic_time()-*started_us>=G_TIME_SPAN_SECOND)
            return false;
        --*remaining;
        if (byte == '\n') {
            if (used && line[used - 1] == '\r') --used;
            line[used] = 0; *length = used; return true;
        }
        if (!byte || used == HEADER_LINE_BYTES - 1) return false;
        line[used++] = (char)byte;
    }
    return false;
}

static bool header_line(GDataInputStream *input, char line[HEADER_LINE_BYTES],
                        gsize *length, size_t *remaining, gint64 deadline, GError **error) {
    return timed_header_line(input,line,length,remaining,deadline,error,NULL);
}

/* Open the configured MJPEG source; default to the separate local raw service. */
VideoInput *video_input_open_raw(void) {
    const char *host = getenv("VIDEO_COMPOSER_RAW_HOST");
    const char *port_text = getenv("VIDEO_COMPOSER_RAW_PORT");
    const char *path = getenv("VIDEO_COMPOSER_RAW_PATH");
    if (!host || !*host) host = "127.0.0.1";
    if (!path || !*path) path = "/";
    if (*path != '/' || strlen(path) > 2048) return NULL;
    for (const unsigned char *p=(const unsigned char *)path; *p; ++p)
        if (*p <= 0x20 || *p == 0x7f) return NULL;
    if (strlen(host) > 253) return NULL;
    for (const unsigned char *p=(const unsigned char *)host; *p; ++p)
        if (!isalnum(*p) && *p!='.' && *p!='-' && *p!='_') return NULL;
    char *end = NULL;
    long port = port_text && *port_text ? strtol(port_text, &end, 10) : 8090;
    if ((port_text && *port_text && (end==port_text || *end)) || port < 1 || port > 65535) return NULL;

    VideoEndpoint endpoint = {.port=(unsigned)port};
    g_strlcpy(endpoint.host,host,sizeof endpoint.host);
    g_strlcpy(endpoint.path,path,sizeof endpoint.path);
    return video_input_open_endpoint(&endpoint);
}

int video_endpoint_parse(const char *url, VideoEndpoint *out) {
    if (!out || !url || !g_str_has_prefix(url,"http://") || strlen(url)>2320) return -1;
    const char *host=url+7, *path=strchr(host,'/');
    if (!path) return -1;
    const char *colon=memchr(host,':',(size_t)(path-host));
    size_t n=(size_t)((colon?colon:path)-host);
    if (!n || n>=sizeof out->host || strlen(path)>=sizeof out->path) return -1;
    for (size_t i=0;i<n;i++)
        if (!g_ascii_isalnum(host[i]) && host[i]!='.' && host[i]!='-' && host[i]!='_') return -1;
    for (const unsigned char *p=(const unsigned char *)path;*p;p++)
        if (*p<=0x20 || *p==0x7f || *p=='#') return -1;
    unsigned port=80;
    if (colon) {
        port=0;
        for (const char *p=colon+1;p<path;p++) {
            if (!g_ascii_isdigit(*p)) return -1;
            port=port*10+(unsigned)(*p-'0');
            if (port>65535) return -1;
        }
        if (!port) return -1;
    }
    memcpy(out->host,host,n);
    out->host[n]=0;
    out->port=port;
    g_strlcpy(out->path,path,sizeof out->path);
    return 0;
}

VideoInput *video_input_open_endpoint(const VideoEndpoint *endpoint) {
    const char *host=endpoint->host, *path=endpoint->path;
    long port=endpoint->port;
    GSocketClient *client = g_socket_client_new();
    g_socket_client_set_family(client, G_SOCKET_FAMILY_IPV4);
    g_socket_client_set_timeout(client, 10);
    GError *error = NULL;
    GSocketConnection *connection = g_socket_client_connect_to_host(client, host, (guint16)port, NULL, &error);
    g_object_unref(client);
    if (!connection) { g_clear_error(&error); return NULL; }

    char request[4096];
    int request_size = snprintf(request, sizeof request,
                                "GET %s HTTP/1.0\r\nHost: %s:%ld\r\n\r\n", path, host, port);
    gsize written = 0;
    GOutputStream *output = g_io_stream_get_output_stream(G_IO_STREAM(connection));
    if (request_size < 0 || (size_t)request_size >= sizeof request ||
        !g_output_stream_write_all(output, request, (gsize)request_size, &written, NULL, &error) ||
        written != (gsize)request_size) {
        g_clear_error(&error);
        g_object_unref(connection);
        return NULL;
    }

    GDataInputStream *input = g_data_input_stream_new(g_io_stream_get_input_stream(G_IO_STREAM(connection)));
    g_socket_set_timeout(g_socket_connection_get_socket(connection), 1);
    const gint64 deadline = g_get_monotonic_time() + 5 * G_TIME_SPAN_SECOND;
    size_t remaining = HEADER_TOTAL_BYTES;
    gsize line_length = 0;
    char line[HEADER_LINE_BYTES];
    int status = 0;
    bool valid = header_line(input, line, &line_length, &remaining, deadline, &error) &&
        sscanf(line, "HTTP/%*u.%*u %d", &status) == 1 && status == 200;
    if (valid) {
        for (int header = 0; header < 64; ++header) {
            if (!header_line(input, line, &line_length, &remaining, deadline, &error)) { valid = false; break; }
            bool complete = line_length == 0;
            if (complete) break;
            if (header == 63) valid = false;
        }
    }
    g_socket_set_timeout(g_socket_connection_get_socket(connection), 10);
    if (!valid || error) {
        g_clear_error(&error);
        g_object_unref(input);
        g_object_unref(connection);
        return NULL;
    }
    VideoInput *stream = g_new0(VideoInput, 1);
    stream->connection = connection;
    stream->input = input;
    return stream;
}

// A socket inactivity timeout alone allows a partial JPEG to trickle in
// indefinitely. Bound the whole live part, including its headers, instead.
static bool live_payload(VideoInput *stream,unsigned char *data,size_t size,int64_t started_us) {
    const gint64 end=started_us+G_TIME_SPAN_SECOND;
    GSocket *socket=stream->connection ? g_socket_connection_get_socket(stream->connection) : NULL;
    size_t used=0;
    while (used<size) {
        gint64 left=end-g_get_monotonic_time();
        if (left<=0) return false;
        if (socket && !g_buffered_input_stream_get_available(G_BUFFERED_INPUT_STREAM(stream->input)) &&
            !g_socket_condition_timed_wait(socket,G_IO_IN,left,NULL,NULL)) return false;
        gssize n=g_input_stream_read(G_INPUT_STREAM(stream->input),data+used,size-used,NULL,NULL);
        if (n<=0) return false;
        used+=(size_t)n;
    }
    return g_get_monotonic_time()<end;
}

int video_input_read_jpeg(VideoInput *stream, unsigned char **out, size_t *len) {
    return video_input_read_timed(stream,out,len,NULL);
}

int video_input_read_timed(VideoInput *stream,unsigned char **out,size_t *len,int64_t *started_us) {
    if (started_us) *started_us=0;
    if (!stream || !out || !len) return -1;
    *out = NULL;
    *len = 0;
    char line[HEADER_LINE_BYTES];
    gsize line_length = 0;
    size_t size = 0;
    size_t remaining = HEADER_TOTAL_BYTES;
    const gint64 deadline = g_get_monotonic_time() + 5 * G_TIME_SPAN_SECOND;
    GError *error = NULL;
    if (stream->connection) g_socket_set_timeout(g_socket_connection_get_socket(stream->connection), 1);
    int header = 0;
    for (; header < 64; ++header) {
        if (!timed_header_line(stream->input, line, &line_length, &remaining, deadline, &error, started_us)) {
            g_clear_error(&error); return -1;
        }
        if (!g_ascii_strncasecmp(line, "Content-Length:", 15)) {
            char *end = NULL;
            errno = 0;
            unsigned long parsed = strtoul(line + 15, &end, 10);
            while (end && g_ascii_isspace(*end)) ++end;
            if (!end || end == line + 15 || *end || errno || !parsed || parsed > 12u*1024*1024) {
                return -1;
            }
            size = (size_t)parsed;
            ++header;
            break;
        }
        if (header == 63) return -1;
    }
    bool blank = false;
    for (; header < 64; ++header) {
        if (!timed_header_line(stream->input, line, &line_length, &remaining, deadline, &error, started_us)) {
            g_clear_error(&error); return -1;
        }
        blank = line_length == 0;
        bool duplicate = !g_ascii_strncasecmp(line, "Content-Length:", 15);
        if (duplicate) return -1;
        if (blank) break;
    }
    if (!blank || error || !size) { g_clear_error(&error); return -1; }
    if (!started_us && stream->connection) g_socket_set_timeout(g_socket_connection_get_socket(stream->connection), 10);
    unsigned char *data = malloc(size);
    gsize read = 0;
    if (!data) return -1;
    bool ok=started_us ? live_payload(stream,data,size,*started_us) :
        (g_input_stream_read_all(G_INPUT_STREAM(stream->input),data,size,&read,NULL,&error) && read==size);
    if (!ok) {
        free(data);
        g_clear_error(&error);
        return -1;
    }
    *out = data;
    *len = size;
    return 0;
}

void video_input_close(VideoInput *stream) {
    if (!stream) return;
    g_clear_object(&stream->input);
    if (stream->connection) {
        g_io_stream_close(G_IO_STREAM(stream->connection), NULL, NULL);
        g_clear_object(&stream->connection);
    }
    g_free(stream);
}
int video_is_green(const unsigned char *bgr, int width, int height) {
    if (!bgr || width<=0 || height<=0 || width>4096 || height>2160) return 0;
    int count=0, green=0;
    for (int y=0;y<height;y+=24) for (int x=0;x<width;x+=24) {
        const uint8_t *p=bgr+3*((size_t)y*width+x);
        green += p[1]>80 && p[1]>3*p[0]+20 && p[1]>3*p[2]+20;
        ++count;
    }
    return 100*green>95*count;
}

static void clear_rect(uint8_t *a,int stride,int x0,int y0,int x1,int y1) {
    for(int y=y0;y<y1;y++) memset(a+y*stride+x0,0,(size_t)(x1-x0));
}

void video_mask_labels(uint8_t *a, int w, int h, int i) {
    clear_rect(a,w,0,0,w*63/480,h*27/270);
    clear_rect(a,w,w*397/480,0,w*473/480,h*27/270);
    clear_rect(a,w,w*189/480,h*243/270,w*282/480,h);
    if(i==2) clear_rect(a,w,0,h*240/270,w*113/480,h);
}

/* Pillow GaussianBlur(2) is three fractional box passes per axis. */
static void blur_axis(const uint8_t *src,uint8_t *dst,int vertical) {
    const unsigned inner=4473924, outer=(16777216-3*inner)/2;
    int extent=vertical?180:320, stride=vertical?320:1;
    for(int y=0;y<180;y++) for(int x=0;x<320;x++) {
        int pos=vertical?y:x, off=y*320+x;
        int a=pos>0?-stride:0,b=pos+1<extent?stride:0;
        int c=pos>1?-2*stride:a,d=pos+2<extent?2*stride:b;
        dst[off]=(uint8_t)((inner*(src[off+a]+src[off]+src[off+b])+
                           outer*(src[off+c]+src[off+d])+(1u<<23))>>24);
    }
}

static int histogram_median_sum(const int hist[511]) {
    int sum=0,low=0,high=0;
    for(int i=0;i<511;i++) {
        int next=sum+hist[i];
        if(sum<=7199 && next>7199) low=i-255;
        if(next>7200) {high=i-255;break;}
        sum=next;
    }
    return low+high;
}

void video_motion(VideoMotion *state, const uint8_t *small, uint8_t *mask,
                   const int sensitivity[4]) {
    /* Motion uses a 320x180 image split into four 160x90 quadrants. */
    uint8_t gray[320*180],temp[320*180];
    for(int n=0;n<320*180;n++) {
        const uint8_t *p=small+3*n;
        gray[n]=(uint8_t)((19595*p[2]+38470*p[1]+7471*p[0]+32768)>>16);
    }
    for(int k=0;k<6;k++) blur_axis(k%2?temp:gray,k%2?gray:temp,k>=3);
    memset(mask,0,sizeof gray);
    if(state->initialized>=2) for(int cam=0;cam<4;cam++) {
        if(sensitivity && sensitivity[cam]==0)continue;
        uint8_t cells[23*40]={0},prior[23*40]={0};
        int hist[511]={0},previous_hist[511]={0},bright=0;
        int ox=cam%2*160, oy=cam/2*90;
        const int base=cam==1?6:9;
        const int level=sensitivity && sensitivity[cam]>=1 && sensitivity[cam]<=10?sensitivity[cam]:5;
        const int threshold=base-(level-5)>1?base-(level-5):1;
        for(int y=0;y<90;y++) for(int x=0;x<160;x++) {
            const int p=(oy+y)*320+ox+x,delta=(int)gray[p]-state->previous[p];
            hist[255+delta]++; bright+=abs(delta)>=12;
            previous_hist[255+state->previous[p]-state->older[p]]++;
        }
        const int drift=histogram_median_sum(hist)/2;
        if(abs(drift)>=10 && bright>=7200) continue;
        const int prior_drift=histogram_median_sum(previous_hist)/2;
        for(int y=0;y<90;y++) for(int x=0;x<160;x++) {
            const int p=(oy+y)*320+ox+x,cell=(y/4)*40+x/4;
            const int delta=(int)gray[p]-state->previous[p]-drift;
            const int before=(int)state->previous[p]-state->older[p]-prior_drift;
            prior[cell]+=abs(before)>=threshold;
            // A one-frame flash reverses back to its original brightness.
            const int two_frame_delta=delta+before;
            cells[cell]+=(delta>=threshold && two_frame_delta>=threshold) ||
                         (delta<=-threshold && two_frame_delta<=-threshold);
        }
        // Confirm a nearby change in the preceding interval. A small moving
        // object can cross a four-pixel cell between rendered frames.
        for(int row=0;row<23;row++) for(int col=0;col<40;col++) {
            int index=row*40+col;
            if(cells[index]<4) {cells[index]=0;continue;}
            int confirmed=0;
            for(int y=row-1;y<=row+1&&!confirmed;y++) for(int x=col-1;x<=col+1;x++)
                if(y>=0 && y<23 && x>=0 && x<40 && prior[y*40+x]>=3) {confirmed=1;break;}
            if(!confirmed) cells[index]=0;
        }
        for(int seed=0;seed<23*40;seed++) {
            if(cells[seed]<3) continue;
            int queue[23*40],end=1,sum=cells[seed]; queue[0]=seed;cells[seed]=0;
            for(int at=0;at<end;at++) {
                int cy=queue[at]/40,cx=queue[at]%40;
                for(int dy=-1;dy<=1;dy++) for(int dx=-1;dx<=1;dx++) {
                    int ny=cy+dy,nx=cx+dx;
                    if(ny<0||ny>=23||nx<0||nx>=40) continue;
                    int p=ny*40+nx;
                    if(cells[p]>=3) {queue[end++]=p;sum+=cells[p];cells[p]=0;}
                }
            }
            if(sum<16) continue;
            for(int q=0;q<end;q++) {
                int cy=(queue[q]/40)*4,cx=(queue[q]%40)*4;
                for(int y=cy;y<cy+4 && y<86;y++) for(int x=cx;x<cx+4;x++) {
                    if(y<4||x<4||x>=156||(y<9&&(x<21||(x>=132&&x<158)))||
                       (y>=81&&x>=63&&x<94)||(cam==2&&y>=80&&x<38)) continue;
                    mask[(oy+y)*320+ox+x]=255;
                }
            }
        }
    }
    if(state->initialized) memcpy(state->older,state->previous,sizeof gray);
    memcpy(state->previous,gray,sizeof gray);
    if(state->initialized<2) state->initialized++;
}
