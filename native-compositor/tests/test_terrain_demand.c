#define _GNU_SOURCE
#include <signal.h>
#include <sys/prctl.h>
#include <unistd.h>
#define main compositor_service_main
#include "core/video_composer.c"
#undef main

static gint brightness=200;
int video_scene_views(const unsigned char *jpeg,size_t len,const unsigned char *direct,
                      int dw,int dh,unsigned char *out) {
    (void)jpeg;(void)len;(void)direct;(void)dw;(void)dh;
    memset(out,g_atomic_int_get(&brightness),4*NVIEW);return 0;
}
static void config(const char *path,bool enabled) {
    char text[128];snprintf(text,sizeof text,"segmentation_enabled=%s\nterrain_minimum_light=20\n",enabled?"on":"off");
    g_assert_true(g_file_set_contents(path,text,-1,NULL));
}
static int worker(void) {
    prctl(PR_SET_PDEATHSIG,SIGKILL);
    char pid[32];snprintf(pid,sizeof pid,"%ld",(long)getpid());
    g_assert_true(g_file_set_contents(g_getenv("TEST_TERRAIN_PID"),pid,-1,NULL));
    uint8_t *map=g_malloc(ALL_MAPS);memset(map,10,ALL_MAPS);
    uLongf capacity=compressBound(ALL_MAPS);uint8_t *packed=g_malloc(capacity);
    g_assert_cmpint(compress2(packed,&capacity,map,ALL_MAPS,1),==,Z_OK);
    for(;;) {
        uint32_t net;uint8_t mask;
        if(fread(&net,1,4,stdin)!=4 || fread(&mask,1,1,stdin)!=1)break;
        size_t size=GUINT32_FROM_BE(net);uint8_t *data=g_malloc(size);
        bool okay=fread(data,1,size,stdin)==size;g_free(data);if(!okay)break;
        (void)mask;
        if(g_getenv("TEST_TERRAIN_DELAY"))g_usleep(20000000);
        uint32_t length=GUINT32_TO_BE((uint32_t)capacity);
        if(fwrite(&length,1,4,stdout)!=4 || fwrite(packed,1,capacity,stdout)!=capacity)break;
        fflush(stdout);
    }
    g_free(map);g_free(packed);return 0;
}
static pid_t read_pid(const char *path) {
    char *text=NULL;if(!g_file_get_contents(path,&text,NULL,NULL))return 0;
    pid_t pid=(pid_t)strtol(text,NULL,10);g_free(text);return pid;
}
static bool alive(pid_t pid) {return pid>0 && kill(pid,0)==0;}
static void raw_frame(void) {
    g_mutex_lock(&lock);put(&raw,g_bytes_new_static("FRAME",5),now());g_mutex_unlock(&lock);
}
static void wait_for_updates(void) {
    double deadline=now()+3;
    while(now()<deadline) {
        raw_frame();g_mutex_lock(&lock);bool okay=scene_updates>0 && labels.bytes;g_mutex_unlock(&lock);
        if(okay)return;
        g_usleep(50000);
    }
    g_assert_cmpuint(scene_updates,>,0);
}
static void demand_case(const char *settings,const char *pidfile) {
    config(settings,false);g_atomic_int_set(&profile_viewers[2],1);
    g_atomic_int_set(&brightness,10);raw_frame();g_thread_unref(g_thread_new("segment-test",segment,NULL));
    g_usleep(400000);g_assert_cmpuint(scene_updates,==,0);g_assert_cmpint(read_pid(pidfile),==,0);
    g_atomic_int_set(&brightness,200);wait_for_updates();
    g_assert_false(segmentation_enabled());g_assert_cmpuint(scene_mask,==,15);
    pid_t child=read_pid(pidfile);g_assert_true(alive(child));
    g_atomic_int_set(&profile_viewers[2],2);g_atomic_int_add(&profile_viewers[2],-1);
    raw_frame();g_usleep(200000);g_assert_true(alive(child));
    g_atomic_int_set(&profile_viewers[0],1);g_atomic_int_set(&profile_viewers[2],0);
    double deadline=now()+1.6;
    while(now()<deadline && alive(child))g_usleep(20000);
    g_assert_false(alive(child));g_mutex_lock(&lock);g_assert_null(labels.bytes);g_mutex_unlock(&lock);
    g_assert_false(segmentation_enabled());
}
static void cancellation_case(const char *settings,const char *pidfile) {
    config(settings,true);g_setenv("TEST_TERRAIN_DELAY","1",TRUE);
    raw_frame();g_thread_unref(g_thread_new("segment-test",segment,NULL));
    pid_t child=0;double deadline=now()+2;
    while(now()<deadline && !(child=read_pid(pidfile)))g_usleep(10000);
    g_assert_true(alive(child));g_usleep(100000);config(settings,false);
    deadline=now()+.9;
    while(now()<deadline && alive(child))g_usleep(10000);
    g_assert_false(alive(child));
}
int main(int argc,char **argv) {
    if(g_getenv("TEST_TERRAIN_WORKER"))return worker();
    if(argc==1) {
        for(int i=0;i<2;i++) {
            char *args[]={argv[0],i?"cancel":"demand",NULL};gint status;
            g_assert_true(g_spawn_sync(NULL,args,NULL,0,NULL,NULL,NULL,NULL,&status,NULL));
            g_assert_true(g_spawn_check_wait_status(status,NULL));
        }
        g_print("2 terrain-demand lifecycle cases passed\n");return 0;
    }
    char *directory=g_dir_make_tmp("terrain-demand-XXXXXX",NULL);g_assert_nonnull(directory);
    char *settings=g_build_filename(directory,"settings.conf",NULL),*pidfile=g_build_filename(directory,"worker.pid",NULL);
    char *program=g_canonicalize_filename(argv[0],NULL);
    g_setenv("VIDEO_COMPOSER_SETTINGS",settings,TRUE);g_setenv("VIDEO_COMPOSER_SCENE_WORKER",program,TRUE);
    g_setenv("TEST_TERRAIN_PID",pidfile,TRUE);g_setenv("TEST_TERRAIN_WORKER","1",TRUE);
    if(!strcmp(argv[1],"demand"))demand_case(settings,pidfile);else cancellation_case(settings,pidfile);
    g_print("%s passed; global drawing settings unchanged\n",argv[1]);
    return 0;
}
