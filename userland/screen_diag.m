#import <Foundation/Foundation.h>
#import <ReplayKit/ReplayKit.h>
#include <fcntl.h>
#include <mach/mach_time.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

struct annibale_touch {
    uint64_t time;
    uint32_t type, finger, x, y;
};

static void send_btn(int fd, uint32_t type, uint32_t btn) {
    struct annibale_touch t = { .time = mach_absolute_time(), .type = type, .finger = btn, .x = 0, .y = 0 };
    write(fd, &t, sizeof(t));
}

int main(int argc, char **argv) {
    @autoreleasepool {
        if (argc > 1 && strcmp(argv[1], "chord") == 0) {
            int fd = open("/dev/annibale-touch", O_WRONLY);
            if (fd < 0) { perror("open"); return 1; }
            send_btn(fd, 4, 1); /* LOCK down */
            send_btn(fd, 4, 2); /* VOLUME_UP down */
            usleep(120000);
            send_btn(fd, 5, 2); /* VOLUME_UP up */
            send_btn(fd, 5, 1); /* LOCK up */
            close(fd);
            printf("screen_diag: sent Lock+VolUp chord\n");
            return 0;
        }
        if (argc > 1 && strcmp(argv[1], "rprec") == 0) {
            dispatch_semaphore_t sem = dispatch_semaphore_create(0);
            RPScreenRecorder *rec = [RPScreenRecorder sharedRecorder];
            printf("screen_diag: RPScreenRecorder avail=%d recording=%d\n", rec.available, rec.recording);
            [rec startRecordingWithHandler:^(NSError *err) {
                printf("screen_diag: startRecording err=%s\n", err ? [[err description] UTF8String] : "nil");
                dispatch_semaphore_signal(sem);
            }];
            dispatch_semaphore_wait(sem, dispatch_time(DISPATCH_TIME_NOW, 8 * NSEC_PER_SEC));
            if (rec.recording) {
                sleep(2);
                dispatch_semaphore_t sem2 = dispatch_semaphore_create(0);
                [rec stopRecordingWithHandler:^(RPPreviewViewController *vc, NSError *err) {
                    printf("screen_diag: stopRecording vc=%s err=%s\n",
                           vc ? "nonnil" : "nil", err ? [[err description] UTF8String] : "nil");
                    dispatch_semaphore_signal(sem2);
                }];
                dispatch_semaphore_wait(sem2, dispatch_time(DISPATCH_TIME_NOW, 8 * NSEC_PER_SEC));
            }
            return 0;
        }
        printf("usage: screen_diag [chord|rprec]\n");
        return 2;
    }
}
