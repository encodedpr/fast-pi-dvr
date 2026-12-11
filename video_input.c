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

/* Open the separate 8090 MJPEG service; the compositor never owns camera capture. */
VideoInput *video_input_open_raw(void) {
    const char *host = getenv("VIDEO_COMPOSER_RAW_HOST");
    const char *port_text = getenv("VIDEO_COMPOSER_RAW_PORT");
    if (!host || !*host) host = "127.0.0.1";
    if (strlen(host) > 253) return NULL;
    for (const unsigned char *p=(const unsigned char *)host; *p; ++p)
        if (!isalnum(*p) && *p!='.' && *p!='-' && *p!='_') return NULL;
    char *end = NULL;
    long port = port_text && *port_text ? strtol(port_text, &end, 10) : 8090;
    if ((port_text && *port_text && (end==port_text || *end)) || port < 1 || port > 65535) return NULL;

    GSocketClient *client = g_socket_client_new();
    g_socket_client_set_family(client, G_SOCKET_FAMILY_IPV4);
    g_socket_client_set_timeout(client, 10);
    GError *error = NULL;
    GSocketConnection *connection = g_socket_client_connect_to_host(client, host, (guint16)port, NULL, &error);
    g_object_unref(client);
    if (!connection) { g_clear_error(&error); return NULL; }

    char request[512];
    int request_size = snprintf(request, sizeof request,
                                "GET / HTTP/1.0\r\nHost: %s:%ld\r\n\r\n", host, port);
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
    g_data_input_stream_set_newline_type(input, G_DATA_STREAM_NEWLINE_TYPE_ANY);
    gsize line_length = 0;
    char *line = g_data_input_stream_read_line(input, &line_length, NULL, &error);
    int status = 0;
    bool valid = line && sscanf(line, "HTTP/%*u.%*u %d", &status) == 1 && status == 200;
    g_free(line);
    if (valid) {
        for (int header = 0; header < 64; ++header) {
            line = g_data_input_stream_read_line(input, &line_length, NULL, &error);
            if (!line) { valid = false; break; }
            bool complete = line_length == 0;
            g_free(line);
            if (complete) break;
            if (header == 63) valid = false;
        }
    }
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

int video_input_read_jpeg(VideoInput *stream, unsigned char **out, size_t *len) {
    if (!stream || !out || !len) return -1;
    *out = NULL;
    *len = 0;
    char *line = NULL;
    gsize line_length = 0;
    size_t size = 0;
    GError *error = NULL;
    for (int header = 0; header < 64; ++header) {
        line = g_data_input_stream_read_line(stream->input, &line_length, NULL, &error);
        if (!line || line_length >= 512) { g_free(line); g_clear_error(&error); return -1; }
        if (!g_ascii_strncasecmp(line, "Content-Length:", 15)) {
            char *end = NULL;
            errno = 0;
            unsigned long parsed = strtoul(line + 15, &end, 10);
            while (end && g_ascii_isspace(*end)) ++end;
            if (!end || end == line + 15 || *end || errno || !parsed || parsed > 12u*1024*1024) {
                g_free(line);
                return -1;
            }
            size = (size_t)parsed;
            g_free(line);
            break;
        }
        g_free(line);
        if (header == 63) return -1;
    }
    line = g_data_input_stream_read_line(stream->input, &line_length, NULL, &error);
    bool blank = line && line_length == 0;
    g_free(line);
    if (!blank || error || !size) { g_clear_error(&error); return -1; }
    unsigned char *data = malloc(size);
    gsize read = 0;
    if (!data || !g_input_stream_read_all(G_INPUT_STREAM(stream->input), data, size,
                                          &read, NULL, &error) || read != size) {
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
        if(sensitivity && sensitivity[cam]==0) continue;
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
