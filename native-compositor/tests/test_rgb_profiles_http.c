/* Isolated protocol contracts: actual handler over owned loopback TCP only. */
#define PORTABLE_DISPATCH_FIXTURE_MAIN rgb8_dispatch_fixture_main
#include "tests/test_dispatch_portable.c"
#undef PORTABLE_DISPATCH_FIXTURE_MAIN
#include <glib/gstdio.h>

typedef struct {Pair sockets;GThread *worker;GString *reply;size_t consumed;} RGBStream;
static gpointer rgb8_request(gpointer data) {
    GSocketConnection *connection=data;http_client(NULL,connection,NULL,&display);
    g_socket_close(g_socket_connection_get_socket(connection),NULL);return NULL;
}
static void reset_streams(void) {
    g_assert_cmpint(g_atomic_int_get(&profile_stream_viewers),==,0);
    g_mutex_lock(&lock);
    for(unsigned i=0;i<8;i++) {
        g_assert_cmpint(g_atomic_int_get(&profile_viewers[i]),==,0);
        g_assert_cmpint(g_atomic_int_get(&profile_rgb_viewers[i]),==,0);
        put(&analytics_profiles[i],NULL,0);put(&analytics_rgb_profiles[i],NULL,0);
    }
    g_mutex_unlock(&lock);
}
static RGBStream begin_request(const char *path,const char *hosts) {
    RGBStream stream={pair(),NULL,g_string_new(NULL),0};GError *error=NULL;
    GSocket *client=g_socket_connection_get_socket(stream.sockets.client);
    g_socket_set_blocking(client,TRUE);g_socket_set_timeout(client,3);
    char *request=g_strdup_printf("GET %s HTTP/1.1\r\n%sConnection: close\r\n\r\n",path,hosts);
    gsize written=0;
    g_assert_true(g_output_stream_write_all(g_io_stream_get_output_stream(G_IO_STREAM(stream.sockets.client)),
        request,strlen(request),&written,NULL,&error));g_assert_no_error(error);
    g_assert_cmpuint(written,==,strlen(request));g_free(request);
    stream.worker=g_thread_new("owned-rgb8-query",rgb8_request,stream.sockets.server);return stream;
}
static RGBStream rgb_http_request(const char *path) {return begin_request(path,"Host: 127.0.0.1:8095\r\n");}
static bool receive_more(RGBStream *stream) {
    char bytes[65536];GError *error=NULL;
    gssize count=g_socket_receive(g_socket_connection_get_socket(stream->sockets.client),bytes,sizeof bytes,NULL,&error);
    g_assert_no_error(error);g_assert_cmpint(count,>=,0);
    if(!count)return false;
    g_string_append_len(stream->reply,bytes,count);
    g_assert_cmpuint(stream->reply->len,<=,VIDEO_PROFILE_RGB_BYTES+16384);return true;
}
static char *read_headers(RGBStream *stream) {
    const char *end=NULL;
    while(!(end=g_strstr_len(stream->reply->str+stream->consumed,
             (gssize)(stream->reply->len-stream->consumed),"\r\n\r\n")))g_assert_true(receive_more(stream));
    size_t length=(size_t)(end-(stream->reply->str+stream->consumed))+4;
    char *headers=g_strndup(stream->reply->str+stream->consumed,length);stream->consumed+=length;return headers;
}
static void finish_request(RGBStream *stream,bool normal_fin) {
    GSocket *client=g_socket_connection_get_socket(stream->sockets.client);
    if(normal_fin)g_assert_true(g_socket_shutdown(client,FALSE,TRUE,NULL));
    else g_socket_close(client,NULL);
    g_thread_join(stream->worker);g_socket_close(client,NULL);
    g_object_unref(stream->sockets.client);g_object_unref(stream->sockets.server);g_string_free(stream->reply,TRUE);
}
static void wait_demand(unsigned profile,bool rgb) {
    gint *viewers=rgb?&profile_rgb_viewers[profile]:&profile_viewers[profile];
    g_mutex_lock(&lock);const gint64 until=g_get_monotonic_time()+2*G_TIME_SPAN_SECOND;
    while(!g_atomic_int_get(viewers))g_assert_true(g_cond_wait_until(&frame_changed,&lock,until));
    g_mutex_unlock(&lock);
}
static GBytes *rgb_frame(unsigned offset) {
    unsigned char *data=g_malloc(VIDEO_PROFILE_RGB_BYTES);
    for(size_t i=0;i<VIDEO_PROFILE_RGB_BYTES;i++)data[i]=(unsigned char)((i+offset)%251);
    return g_bytes_new_take(data,VIDEO_PROFILE_RGB_BYTES);
}
static void publish_profile(unsigned profile,bool rgb,GBytes *bytes,double at) {
    g_mutex_lock(&lock);put(rgb?&analytics_rgb_profiles[profile]:&analytics_profiles[profile],g_bytes_ref(bytes),at);
    g_mutex_unlock(&lock);
}
static void assert_intro(const char *headers,bool rgb) {
    g_assert_true(g_str_has_prefix(headers,"HTTP/1.0 200 OK\r\n"));
    g_assert_nonnull(strstr(headers,"\r\nX-Overlay-Profiles: 1\r\n"));
    g_assert_nonnull(strstr(headers,"\r\nX-Overlay-Profile-Formats: jpeg,rgb8-v1\r\n"));
    g_assert_nonnull(strstr(headers,"\r\nContent-Type: multipart/x-mixed-replace; boundary=frame\r\n"));
    if(rgb)g_assert_nonnull(strstr(headers,"\r\nX-Overlay-Frame-Format: rgb8-v1\r\n"));
    else g_assert_null(strstr(headers,"X-Overlay-Frame-Format:"));
}
static void assert_part(RGBStream *stream,bool rgb,GBytes *expected) {
    char *headers=read_headers(stream);g_assert_true(g_str_has_prefix(headers,"--frame\r\n"));
    g_assert_nonnull(strstr(headers,rgb?"Content-Type: application/x-overlay-rgb8\r\n":"Content-Type: image/jpeg\r\n"));
    if(rgb) {
        g_assert_nonnull(strstr(headers,"\r\nX-Width: 1920\r\n"));
        g_assert_nonnull(strstr(headers,"\r\nX-Height: 1080\r\n"));
        g_assert_nonnull(strstr(headers,"\r\nX-Stride: 5760\r\n"));
    }
    const char *length_header=strstr(headers,"\r\nContent-Length: ");g_assert_nonnull(length_header);
    char *end=NULL;guint64 length=g_ascii_strtoull(length_header+18,&end,10);
    g_assert_true(g_str_has_prefix(end,"\r\n"));gsize expected_size=0;const void *pixels=g_bytes_get_data(expected,&expected_size);
    g_assert_cmpuint(length,==,expected_size);
    if(rgb)g_assert_cmpuint(length,==,6220800);
    while(stream->reply->len-stream->consumed<length+2)g_assert_true(receive_more(stream));
    g_assert_cmpmem(stream->reply->str+stream->consumed,length,pixels,expected_size);
    g_assert_cmpmem(stream->reply->str+stream->consumed+length,2,"\r\n",2);
    stream->consumed+=(size_t)length+2;g_free(headers);
}
static void assert_error(const char *path,const char *hosts,int status) {
    RGBStream stream=begin_request(path,hosts);
    while(receive_more(&stream)){}
    char prefix[32];g_snprintf(prefix,sizeof prefix,"HTTP/1.0 %d ",status);
    g_assert_true(g_str_has_prefix(stream.reply->str,prefix));
    const char *body=strstr(stream.reply->str,"\r\n\r\n"),*length_header=strstr(stream.reply->str,"\r\nContent-Length: ");
    g_assert_nonnull(body);g_assert_nonnull(length_header);body+=4;
    const guint64 length=g_ascii_strtoull(length_header+18,NULL,10);
    g_assert_cmpuint(stream.reply->len-(gsize)(body-stream.reply->str),==,length);
    json_tokener *parser=json_tokener_new();json_object *value=json_tokener_parse_ex(parser,body,(int)length);
    g_assert_cmpint(json_tokener_get_error(parser),==,json_tokener_success);g_assert_nonnull(value);
    g_assert_cmpuint(json_tokener_get_parse_end(parser),==,length);
    json_object_put(value);json_tokener_free(parser);finish_request(&stream,false);
}
static void full_rgb_payload_and_headers(void) {
    reset_streams();RGBStream stream=rgb_http_request("/analytics?overlays=1&format=rgb8-v1");wait_demand(1,true);
    g_assert_cmpint(g_atomic_int_get(&profile_stream_viewers),==,1);
    g_assert_cmpint(g_atomic_int_get(&profile_viewers[1]),==,0);
    GBytes *pixels=rgb_frame(17);publish_profile(1,true,pixels,now());
    char *headers=read_headers(&stream);assert_intro(headers,true);g_free(headers);assert_part(&stream,true,pixels);
    finish_request(&stream,false);g_bytes_unref(pixels);reset_streams();
}
static void legacy_jpeg_query_is_unchanged(void) {
    reset_streams();RGBStream stream=rgb_http_request("/analytics?overlays=3");wait_demand(3,false);
    const unsigned char data[]={0xff,0xd8,'O','W','N','E','D',0xff,0xd9};GBytes *jpeg=g_bytes_new(data,sizeof data);
    publish_profile(3,false,jpeg,now());char *headers=read_headers(&stream);assert_intro(headers,false);g_free(headers);
    assert_part(&stream,false,jpeg);finish_request(&stream,false);g_bytes_unref(jpeg);reset_streams();
}
static void malformed_queries_are_rejected(void) {
    reset_streams();const char *paths[]={"/analytics?overlays=8&format=rgb8-v1","/analytics?overlays=1&format=rgb8-v2",
        "/analytics?overlays=1&format=jpeg","/analytics?overlays=1&format=rgb8-v1&format=rgb8-v1",
        "/analytics?overlays=1&overlays=2&format=rgb8-v1","/analytics?format=rgb8-v1&overlays=1",
        "/analytics?overlays=1&format=rgb8-v1&unknown=1","/analytics?overlays="};
    for(size_t i=0;i<G_N_ELEMENTS(paths);i++)assert_error(paths[i],"Host: 127.0.0.1:8095\r\n",400);
    reset_streams();
}
static void bad_or_duplicate_hosts_are_rejected(void) {
    reset_streams();const char *hosts[]={"Host: untrusted.example:8095\r\n","Host: 127.0.0.1:8096\r\n",
        "Host: 127.0.0.1:8095\r\nHost: localhost:8095\r\n",""};
    for(size_t i=0;i<G_N_ELEMENTS(hosts);i++)assert_error("/analytics?overlays=1&format=rgb8-v1",hosts[i],403);
    reset_streams();
}
static void jpeg_and_rgb_share_viewer_budget(void) {
    reset_streams();g_atomic_int_set(&profile_stream_viewers,8);
    assert_error("/analytics?overlays=1&format=rgb8-v1","Host: 127.0.0.1:8095\r\n",503);
    assert_error("/analytics?overlays=1","Host: 127.0.0.1:8095\r\n",503);
    g_assert_cmpint(g_atomic_int_get(&profile_stream_viewers),==,8);g_atomic_int_set(&profile_stream_viewers,0);reset_streams();
}
static void stale_first_frame_and_fin_release(void) {
    reset_streams();GBytes *stale=rgb_frame(3),*fresh=rgb_frame(59);publish_profile(2,true,stale,now()-10);
    RGBStream stream=rgb_http_request("/analytics?overlays=2&format=rgb8-v1");wait_demand(2,true);
    g_mutex_lock(&lock);g_assert_null(analytics_rgb_profiles[2].bytes);g_mutex_unlock(&lock);
    g_assert_cmpint(g_socket_condition_check(g_socket_connection_get_socket(stream.sockets.client),G_IO_IN)&G_IO_IN,==,0);
    publish_profile(2,true,fresh,now());char *headers=read_headers(&stream);assert_intro(headers,true);g_free(headers);
    assert_part(&stream,true,fresh);finish_request(&stream,true);
    g_assert_cmpint(g_atomic_int_get(&profile_rgb_viewers[2]),==,0);
    g_assert_cmpint(g_atomic_int_get(&profile_stream_viewers),==,0);
    g_mutex_lock(&lock);g_assert_null(analytics_rgb_profiles[2].bytes);g_mutex_unlock(&lock);
    g_bytes_unref(stale);g_bytes_unref(fresh);reset_streams();
}
static void wrong_rgb_payload_length_closes_without_part(void) {
    reset_streams();RGBStream stream=rgb_http_request("/analytics?overlays=5&format=rgb8-v1");wait_demand(5,true);
    GBytes *wrong=g_bytes_new_static("WRONG-LENGTH",12);publish_profile(5,true,wrong,now());
    while(receive_more(&stream)){}
    char *headers=read_headers(&stream);assert_intro(headers,true);g_free(headers);
    g_assert_cmpuint(stream.reply->len,==,stream.consumed);g_assert_null(strstr(stream.reply->str,"--frame\r\n"));
    finish_request(&stream,false);g_bytes_unref(wrong);reset_streams();
}
static void typed_demand_and_first_frame_are_independent(void) {
    reset_streams();RGBStream jpeg_stream=rgb_http_request("/analytics?overlays=7");wait_demand(7,false);
    GBytes *jpeg=g_bytes_new_static("OWNED-JPEG",10);const double at=now();publish_profile(7,false,jpeg,at);
    char *headers=read_headers(&jpeg_stream);assert_intro(headers,false);g_free(headers);assert_part(&jpeg_stream,false,jpeg);
    GBytes *prior=rgb_frame(2);publish_profile(7,true,prior,at);
    RGBStream rgb_stream=rgb_http_request("/analytics?overlays=7&format=rgb8-v1");wait_demand(7,true);
    g_assert_cmpint(g_atomic_int_get(&profile_stream_viewers),==,2);
    g_assert_cmpint(g_atomic_int_get(&profile_viewers[7]),==,1);
    g_mutex_lock(&lock);g_assert_null(analytics_rgb_profiles[7].bytes);g_assert_nonnull(analytics_profiles[7].bytes);g_mutex_unlock(&lock);
    GBytes *fresh=rgb_frame(89);publish_profile(7,true,fresh,at);
    headers=read_headers(&rgb_stream);assert_intro(headers,true);g_free(headers);assert_part(&rgb_stream,true,fresh);
    finish_request(&rgb_stream,true);g_assert_cmpint(g_atomic_int_get(&profile_stream_viewers),==,1);
    g_assert_cmpint(g_atomic_int_get(&profile_viewers[7]),==,1);
    finish_request(&jpeg_stream,true);g_bytes_unref(jpeg);g_bytes_unref(prior);g_bytes_unref(fresh);reset_streams();
}
int main(int argc,char **argv) {
    g_test_init(&argc,&argv,NULL);char *directory=g_dir_make_tmp("rgb8-http-owned-XXXXXX",NULL);g_assert_nonnull(directory);
    char *settings=g_build_filename(directory,"absent-settings.conf",NULL);g_setenv("VIDEO_COMPOSER_SETTINGS",settings,TRUE);
    g_test_add_func("/rgb8-http/full-payload-headers",full_rgb_payload_and_headers);
    g_test_add_func("/rgb8-http/legacy-jpeg",legacy_jpeg_query_is_unchanged);
    g_test_add_func("/rgb8-http/malformed-query",malformed_queries_are_rejected);
    g_test_add_func("/rgb8-http/host-access",bad_or_duplicate_hosts_are_rejected);
    g_test_add_func("/rgb8-http/shared-budget",jpeg_and_rgb_share_viewer_budget);
    g_test_add_func("/rgb8-http/stale-first-normal-fin",stale_first_frame_and_fin_release);
    g_test_add_func("/rgb8-http/wrong-payload-length",wrong_rgb_payload_length_closes_without_part);
    g_test_add_func("/rgb8-http/typed-demand-freshness",typed_demand_and_first_frame_are_independent);
    const int result=g_test_run();g_free(settings);g_rmdir(directory);g_free(directory);return result;
}
