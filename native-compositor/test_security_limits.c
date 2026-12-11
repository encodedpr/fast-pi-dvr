/* Local synthetic fixtures only: no requests to a running compositor. */
#define _GNU_SOURCE
#include <sys/socket.h>
#include <unistd.h>
#define main compositor_service_main
#include "video_composer.c"
#undef main
#undef _POSIX_C_SOURCE
#include "video_input.c"

char *image_overlay_list(double at) { (void)at; return g_strdup("[]"); }
int image_overlay_apply(const char *json, size_t length, double at, char *error, size_t cap) {
    (void)json;(void)length;(void)at;(void)error;(void)cap; return 200;
}
void person_distance_estimate(const double b[][5], size_t n, unsigned w, unsigned h,
                             double scale, PersonDistances *out) {
    (void)b;(void)n;(void)w;(void)h;(void)scale;
    out->closest_m=NAN;for(int i=0;i<4;i++)out->quadrant_m[i]=NAN;
}

static VideoInput fixture_input(const char *bytes, size_t size) {
    GInputStream *memory=g_memory_input_stream_new_from_data(bytes,size,NULL);
    VideoInput result={NULL,g_data_input_stream_new(memory)};
    g_data_input_stream_set_newline_type(result.input,G_DATA_STREAM_NEWLINE_TYPE_ANY);
    g_object_unref(memory);return result;
}
static void jpeg_frame(void) {
    const char *frame="--frame\r\nContent-Type: image/jpeg\r\nContent-Length: 4\r\n\r\nJPEG\r\n";
    VideoInput input=fixture_input(frame,strlen(frame));
    unsigned char *data=NULL;size_t size=0;
    g_assert_cmpint(video_input_read_jpeg(&input,&data,&size),==,0);
    g_assert_cmpuint(size,==,4);g_assert_cmpmem(data,size,"JPEG",4);
    free(data);g_object_unref(input.input);
}
static void aggregate_headers(void) {
    GString *frame=g_string_new("--frame\r\n");
    char value[301];memset(value,'a',300);value[300]=0;
    for(int i=0;i<30;i++)g_string_append_printf(frame,"X-Test: %s\r\n",value);
    g_string_append(frame,"Content-Length: 4\r\n\r\nJPEG");
    VideoInput input=fixture_input(frame->str,frame->len);
    unsigned char *data=NULL;size_t size=0;
    g_assert_cmpint(video_input_read_jpeg(&input,&data,&size),==,-1);
    g_assert_null(data);g_assert_cmpuint(size,==,0);
    g_object_unref(input.input);g_string_free(frame,TRUE);
}
static void bounded_header_line(void) {
    char source[600];memset(source,'a',sizeof source);source[sizeof source-1]='\n';
    VideoInput input=fixture_input(source,sizeof source);
    char line[HEADER_LINE_BYTES];gsize length=0;size_t budget=HEADER_TOTAL_BYTES;GError *error=NULL;
    g_assert_false(header_line(input.input,line,&length,&budget,g_get_monotonic_time()+G_TIME_SPAN_SECOND,&error));
    g_assert_cmpuint(budget,>=,HEADER_TOTAL_BYTES-HEADER_LINE_BYTES);
    g_clear_error(&error);g_object_unref(input.input);
    input=fixture_input("ok\r\n",4);budget=HEADER_TOTAL_BYTES;
    g_assert_true(header_line(input.input,line,&length,&budget,g_get_monotonic_time()+G_TIME_SPAN_SECOND,&error));
    g_assert_cmpstr(line,==,"ok");g_assert_cmpuint(budget,==,HEADER_TOTAL_BYTES-4);
    g_object_unref(input.input);
}
static void expired_headers(void) {
    VideoInput input=fixture_input("ok\r\n",4);
    char line[HEADER_LINE_BYTES];gsize length=0;size_t budget=HEADER_TOTAL_BYTES;GError *error=NULL;
    g_assert_false(header_line(input.input,line,&length,&budget,g_get_monotonic_time()-1,&error));
    g_assert_cmpuint(budget,==,HEADER_TOTAL_BYTES);g_assert_no_error(error);
    g_object_unref(input.input);
}
typedef struct {GSocketConnection *server;GThread *thread;int peer;} Client;
static gpointer serve_fixture(gpointer context) {
    GSocketConnection *connection=context;
    http_client(NULL,connection,NULL,&display);
    g_io_stream_close(G_IO_STREAM(connection),NULL,NULL);
    g_object_unref(connection);return NULL;
}
static Client fixture_request(const char *path) {
    int pair[2];g_assert_cmpint(socketpair(AF_UNIX,SOCK_STREAM,0,pair),==,0);
    GSocket *socket=g_socket_new_from_fd(pair[0],NULL);g_assert_nonnull(socket);
    Client client={g_socket_connection_factory_create_connection(socket),NULL,pair[1]};
    g_object_unref(socket);
    struct timeval timeout={2,0};setsockopt(pair[1],SOL_SOCKET,SO_RCVTIMEO,&timeout,sizeof timeout);
    char text[256];int size=snprintf(text,sizeof text,"GET %s HTTP/1.0\r\nHost: localhost\r\n\r\n",path);
    g_assert_cmpint(write(pair[1],text,(size_t)size),==,size);
    client.thread=g_thread_new("fixture",serve_fixture,client.server);return client;
}
static int response(Client *client) {
    char buffer[512]={0};ssize_t size=read(client->peer,buffer,sizeof buffer-1);
    g_assert_cmpint(size,>,0);int status=0;
    g_assert_cmpint(sscanf(buffer,"HTTP/%*u.%*u %d",&status),==,1);return status;
}
static void finish(Client *client) {
    shutdown(client->peer,SHUT_RDWR);close(client->peer);g_thread_join(client->thread);
}
static void stream_routes(void) {
    Client stream=fixture_request("/stream");g_assert_cmpint(response(&stream),==,200);finish(&stream);
    Client root=fixture_request("/");g_assert_cmpint(response(&root),==,200);finish(&root);
    Client missing=fixture_request("/missing");g_assert_cmpint(response(&missing),==,404);finish(&missing);
}
static void viewer_capacity(void) {
    Client clients[8];
    for(int i=0;i<8;i++){clients[i]=fixture_request("/stream");g_assert_cmpint(response(&clients[i]),==,200);}
    Client extra=fixture_request("/stream");g_assert_cmpint(response(&extra),==,503);finish(&extra);
    Client status=fixture_request("/people-status");g_assert_cmpint(response(&status),==,200);finish(&status);
    for(int i=0;i<8;i++)finish(&clients[i]);
    Client recovered=fixture_request("/stream");g_assert_cmpint(response(&recovered),==,200);finish(&recovered);
}
static void empty_viewer_disconnect(void) {
    g_mutex_lock(&lock);release(&display);g_mutex_unlock(&lock);
    Client client=fixture_request("/stream");g_assert_cmpint(response(&client),==,200);
    shutdown(client.peer,SHUT_RDWR);close(client.peer);
    const gint64 until=g_get_monotonic_time()+2*G_TIME_SPAN_SECOND;
    while(g_atomic_int_get(&display_viewers) && g_get_monotonic_time()<until)g_usleep(10000);
    g_assert_cmpint(g_atomic_int_get(&display_viewers),==,0);
    g_thread_join(client.thread);
    put(&display,g_bytes_new_static("JPEG",4),now());
}
static void empty_viewer_timeout(void) {
    g_mutex_lock(&lock);release(&display);g_mutex_unlock(&lock);
    const double started=now();
    Client client=fixture_request("/stream");g_assert_cmpint(response(&client),==,200);
    struct timeval timeout={12,0};setsockopt(client.peer,SOL_SOCKET,SO_RCVTIMEO,&timeout,sizeof timeout);
    char byte;g_assert_cmpint(read(client.peer,&byte,1),==,0);
    g_assert_cmpfloat(now()-started,>=,9.5);g_assert_cmpfloat(now()-started,<,12);
    finish(&client);g_assert_cmpint(g_atomic_int_get(&display_viewers),==,0);
    put(&display,g_bytes_new_static("JPEG",4),now());
}
int main(int argc,char **argv) {
    alarm(30);signal(SIGPIPE,SIG_IGN);g_test_init(&argc,&argv,NULL);
    put(&display,g_bytes_new_static("JPEG",4),now());
    g_test_add_func("/input/jpeg-frame",jpeg_frame);
    g_test_add_func("/input/aggregate-headers",aggregate_headers);
    g_test_add_func("/input/bounded-header-line",bounded_header_line);
    g_test_add_func("/input/expired-headers",expired_headers);
    g_test_add_func("/http/stream-routes",stream_routes);
    g_test_add_func("/http/viewer-capacity",viewer_capacity);
    g_test_add_func("/http/empty-viewer-disconnect",empty_viewer_disconnect);
    g_test_add_func("/http/empty-viewer-timeout",empty_viewer_timeout);
    int result=g_test_run();release(&display);return result;
}
