/* Actual bounded status response over fixture-owned TCP, no running services. */
#define PORTABLE_DISPATCH_FIXTURE_MAIN status_dispatch_fixture_main
#include "test_dispatch_portable.c"
#undef PORTABLE_DISPATCH_FIXTURE_MAIN
#include <float.h>

static gpointer status_request(gpointer data) {
    GSocketConnection *connection=data;
    http_client(NULL,connection,NULL,&display);
    g_socket_close(g_socket_connection_get_socket(connection),NULL);
    return NULL;
}
static json_object *read_status_code(int expected_code) {
    Pair sockets=pair();GError *error=NULL;
    GSocket *client=g_socket_connection_get_socket(sockets.client);
    g_socket_set_blocking(client,TRUE);g_socket_set_timeout(client,2);
    const char request[]="GET /people-status HTTP/1.1\r\nHost: 127.0.0.1:8095\r\nConnection: close\r\n\r\n";
    gsize sent=0;
    g_assert_true(g_output_stream_write_all(g_io_stream_get_output_stream(G_IO_STREAM(sockets.client)),
        request,sizeof request-1,&sent,NULL,&error));g_assert_no_error(error);
    g_assert_cmpuint(sent,==,sizeof request-1);
    GThread *worker=g_thread_new("owned-status",status_request,sockets.server);
    GString *reply=g_string_new(NULL);
    for(;;) {
        char bytes[4096];gssize count=g_socket_receive(client,bytes,sizeof bytes,NULL,&error);
        g_assert_no_error(error);g_assert_cmpint(count,>=,0);
        if(!count)break;
        g_string_append_len(reply,bytes,count);g_assert_cmpuint(reply->len,<,65536);
    }
    g_thread_join(worker);g_object_unref(sockets.client);g_object_unref(sockets.server);
    char prefix[32];g_snprintf(prefix,sizeof prefix,"HTTP/1.0 %d ",expected_code);
    g_assert_true(g_str_has_prefix(reply->str,prefix));
    g_assert_nonnull(strstr(reply->str,"\r\nContent-Type: application/json\r\n"));
    const char *length_header=strstr(reply->str,"\r\nContent-Length: ");
    const char *body=strstr(reply->str,"\r\n\r\n");g_assert_nonnull(length_header);g_assert_nonnull(body);
    char *end=NULL;const guint64 length=g_ascii_strtoull(length_header+18,&end,10);
    g_assert_nonnull(end);g_assert_true(end>length_header+18);g_assert_true(g_str_has_prefix(end,"\r\n"));
    body+=4;g_assert_cmpuint((guint64)(reply->len-(gsize)(body-reply->str)),==,length);
    json_tokener *parser=json_tokener_new();
    json_object *value=json_tokener_parse_ex(parser,body,(int)length);
    g_assert_cmpint(json_tokener_get_error(parser),==,json_tokener_success);
    g_assert_cmpuint(json_tokener_get_parse_end(parser),==,length);
    g_assert_true(json_object_is_type(value,json_type_object));
    json_tokener_free(parser);g_string_free(reply,TRUE);return value;
}
static json_object *read_status(void) {return read_status_code(200);}
static void status_contains_profile_metrics(void) {
    json_object *value=read_status(),*calls=NULL,*same=NULL,*stats=NULL;
    g_assert_true(json_object_object_get_ex(value,"render_calls",&calls));
    g_assert_true(json_object_object_get_ex(value,"same_raw_render_calls",&same));
    g_assert_true(json_object_object_get_ex(value,"profile_jpeg_cache",&stats));
    g_assert_true(json_object_is_type(calls,json_type_int));
    g_assert_true(json_object_is_type(same,json_type_int));
    g_assert_true(json_object_is_type(stats,json_type_object));
    for(size_t i=0;i<4;i++) {
        const char *keys[]={"hits","misses","encodes","retained_bytes"};json_object *field=NULL;
        g_assert_true(json_object_object_get_ex(stats,keys[i],&field));
        g_assert_true(json_object_is_type(field,json_type_int));
    }
    json_object_put(value);
}
static void set_status_counters(uint64_t value) {
    g_mutex_lock(&lock);
    native_render_calls=value;native_same_raw_calls=value;
    native_profile_stats=(VideoProfileJpegStats){value,value,value,value};
    people_updates=value;rendered_update=value;scene_updates=value;
    g_mutex_unlock(&lock);
}
static void assert_counter(json_object *object,const char *key,uint64_t expected,const char *decimal) {
    json_object *value=NULL;g_assert_true(json_object_object_get_ex(object,key,&value));
    g_assert_true(json_object_is_type(value,json_type_int));
    g_assert_cmpuint(json_object_get_uint64(value),==,expected);
    g_assert_cmpstr(json_object_get_string(value),==,decimal);
}
static void exact_status_counters(uint64_t expected,const char *decimal) {
    set_status_counters(expected);json_object *value=read_status(),*stats=NULL;
    assert_counter(value,"render_calls",expected,decimal);
    assert_counter(value,"same_raw_render_calls",expected,decimal);
    assert_counter(value,"updates",expected,decimal);
    assert_counter(value,"rendered_update",expected,decimal);
    assert_counter(value,"scene_updates",expected,decimal);
    g_assert_true(json_object_object_get_ex(value,"profile_jpeg_cache",&stats));
    const char *keys[]={"hits","misses","encodes","retained_bytes"};
    for(size_t i=0;i<4;i++)assert_counter(stats,keys[i],expected,decimal);
    json_object_put(value);set_status_counters(0);
}
static void zero_status_counters(void) {exact_status_counters(0,"0");}
static void maximum_status_counters(void) {exact_status_counters(UINT64_MAX,"18446744073709551615");}
static void oversized_status_returns_complete_error(void) {
    g_mutex_lock(&lock);
    const double saved[]={people_ms,people_render_ms,frame_render_ms,scene_ms,scene_cpu_ms};
    people_ms=people_render_ms=frame_render_ms=scene_ms=scene_cpu_ms=DBL_MAX;
    g_mutex_unlock(&lock);
    json_object *value=read_status_code(500),*error=NULL;
    g_assert_true(json_object_object_get_ex(value,"error",&error));
    g_assert_cmpstr(json_object_get_string(error),==,"Status unavailable");
    json_object_put(value);
    g_mutex_lock(&lock);
    people_ms=saved[0];people_render_ms=saved[1];frame_render_ms=saved[2];scene_ms=saved[3];scene_cpu_ms=saved[4];
    g_mutex_unlock(&lock);
}
int main(int argc,char **argv) {
    g_test_init(&argc,&argv,NULL);
    g_test_add_func("/status/profile-metrics-fields",status_contains_profile_metrics);
    g_test_add_func("/status/profile-metrics-zero",zero_status_counters);
    g_test_add_func("/status/profile-metrics-uint64-max",maximum_status_counters);
    g_test_add_func("/status/profile-metrics-overflow-error",oversized_status_returns_complete_error);
    return g_test_run();
}
