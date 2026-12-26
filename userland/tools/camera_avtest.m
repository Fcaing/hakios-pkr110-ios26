/*
 * camera_avtest.m -- End-to-end AVFoundation verification tool for OnePlus Ace 5 Pro (pkr110).
 * Logs authorization status, runtime errors, interruptions, preview frames, still capture, and movie recording.
 * Also provides --kill-proc <name> and --unlink <path> helpers for clean automated testing.
 */
#import <AVFoundation/AVFoundation.h>
#import <CoreMedia/CoreMedia.h>
#import <CoreVideo/CoreVideo.h>
#import <Foundation/Foundation.h>
#include <sys/sysctl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int
kill_by_name(const char *target)
{
    int mib[4] = { CTL_KERN, KERN_PROC, KERN_PROC_ALL, 0 };
    size_t sz = 0;
    if (sysctl(mib, 4, NULL, &sz, NULL, 0) != 0 || sz == 0) {
        printf("kill_proc: sysctl size failed\n");
        return 1;
    }
    sz += sz / 4;
    struct kinfo_proc *kp = malloc(sz);
    if (!kp) return 1;
    if (sysctl(mib, 4, kp, &sz, NULL, 0) != 0) {
        free(kp);
        printf("kill_proc: sysctl list failed\n");
        return 1;
    }
    int count = (int)(sz / sizeof(struct kinfo_proc));
    int killed = 0;
    for (int i = 0; i < count; i++) {
        pid_t p = kp[i].kp_proc.p_pid;
        const char *name = kp[i].kp_proc.p_comm;
        if (p <= 1 || p == getpid()) continue;
        if (strncmp(name, target, 16) == 0 || strcmp(name, target) == 0) {
            int rc = kill(p, SIGTERM);
            printf("kill_proc: SIGTERM %s[%d] rc=%d\n", name, (int)p, rc);
            if (rc == 0) killed++;
        }
    }
    free(kp);
    printf("kill_proc: matched=%d\n", killed);
    return 0;
}

@interface PkrPreviewDelegate : NSObject <AVCaptureVideoDataOutputSampleBufferDelegate>
@property (nonatomic, assign) int target;
@property (nonatomic, assign) int count;
@property (nonatomic, assign) double lastMeanY;
@property (nonatomic, assign) int lastW;
@property (nonatomic, assign) int lastH;
@property (nonatomic, strong) dispatch_semaphore_t done;
@end

@implementation PkrPreviewDelegate
- (void)captureOutput:(AVCaptureOutput *)output
didOutputSampleBuffer:(CMSampleBufferRef)sb
       fromConnection:(AVCaptureConnection *)conn
{
    (void)output; (void)conn;
    self.count++;
    CVImageBufferRef pb = CMSampleBufferGetImageBuffer(sb);
    if (pb != NULL && (self.count == 1 || self.count == self.target)) {
        CVPixelBufferLockBaseAddress(pb, kCVPixelBufferLock_ReadOnly);
        size_t w = CVPixelBufferGetWidth(pb);
        size_t h = CVPixelBufferGetHeight(pb);
        const uint8_t *y = CVPixelBufferGetBaseAddressOfPlane(pb, 0);
        size_t stride = CVPixelBufferGetBytesPerRowOfPlane(pb, 0);
        double sum = 0.0;
        size_t n = 0;
        if (y != NULL && w > 0 && h > 0) {
            for (size_t r = 0; r < h; r += 8) {
                const uint8_t *row = y + r * stride;
                for (size_t c = 0; c < w; c += 8) {
                    sum += row[c];
                    n++;
                }
            }
        }
        CVPixelBufferUnlockBaseAddress(pb, kCVPixelBufferLock_ReadOnly);
        self.lastW = (int)w;
        self.lastH = (int)h;
        self.lastMeanY = n > 0 ? sum / (double)n : 0.0;
        printf("  preview frame %d: %dx%d meanY=%.1f\n", self.count, self.lastW, self.lastH, self.lastMeanY);
    }
    if (self.count >= self.target && self.done != nil) {
        dispatch_semaphore_signal(self.done);
    }
}
@end

@interface PkrPhotoDelegate : NSObject <AVCapturePhotoCaptureDelegate>
@property (nonatomic, copy) NSString *outPath;
@property (nonatomic, assign) BOOL ok;
@property (nonatomic, assign) unsigned long long bytes;
@property (nonatomic, copy) NSString *errText;
@property (nonatomic, strong) dispatch_semaphore_t done;
@end

@implementation PkrPhotoDelegate
- (void)captureOutput:(AVCapturePhotoOutput *)output
didFinishProcessingPhoto:(AVCapturePhoto *)photo
                error:(NSError *)error
{
    (void)output;
    if (error != nil) {
        self.errText = [error description];
        printf("  still error: %s\n", self.errText.UTF8String);
    } else {
        NSData *data = [photo fileDataRepresentation];
        if (data != nil && data.length > 0) {
            self.bytes = (unsigned long long)data.length;
            if (self.outPath.length > 0) {
                [data writeToFile:self.outPath atomically:YES];
            }
            self.ok = YES;
            printf("  still captured: %llu bytes -> %s\n", self.bytes,
                   self.outPath.length > 0 ? self.outPath.UTF8String : "(memory)");
        } else {
            self.errText = @"empty photo data";
            printf("  still error: empty photo data\n");
        }
    }
    if (self.done != nil) dispatch_semaphore_signal(self.done);
}
@end

@interface PkrMovieDelegate : NSObject <AVCaptureFileOutputRecordingDelegate>
@property (nonatomic, assign) BOOL ok;
@property (nonatomic, copy) NSString *errText;
@property (nonatomic, strong) dispatch_semaphore_t done;
@end

@implementation PkrMovieDelegate
- (void)captureOutput:(AVCaptureFileOutput *)output
didFinishRecordingToOutputFileAtURL:(NSURL *)url
      fromConnections:(NSArray<AVCaptureConnection *> *)conns
                error:(NSError *)error
{
    (void)output; (void)url; (void)conns;
    if (error != nil) {
        self.errText = [error description];
        printf("  movie error: %s\n", self.errText.UTF8String);
    } else {
        self.ok = YES;
    }
    if (self.done != nil) dispatch_semaphore_signal(self.done);
}
@end

static AVCaptureDevice *
pick_device(const char *cam_sel, NSArray<AVCaptureDevice *> *devices)
{
    if (strcmp(cam_sel, "uw") == 0) {
        for (AVCaptureDevice *d in devices) {
            if (d.position == AVCaptureDevicePositionBack &&
                [d.deviceType isEqualToString:AVCaptureDeviceTypeBuiltInUltraWideCamera]) {
                return d;
            }
        }
    } else if (strcmp(cam_sel, "front") == 0) {
        for (AVCaptureDevice *d in devices) {
            if (d.position == AVCaptureDevicePositionFront) {
                return d;
            }
        }
    } else {
        for (AVCaptureDevice *d in devices) {
            if (d.position == AVCaptureDevicePositionBack &&
                [d.deviceType isEqualToString:AVCaptureDeviceTypeBuiltInWideAngleCamera]) {
                return d;
            }
        }
    }
    return devices.firstObject;
}

int
main(int argc, char **argv)
{
    @autoreleasepool {
        setvbuf(stdout, NULL, _IOLBF, 0);
        const char *cam_sel = "back";
        const char *still_path = NULL;
        const char *movie_path = NULL;
        int want_frames = 0;
        int rec_seconds = 3;
        int timeout_sec = 12;

        for (int i = 1; i < argc; i++) {
            if (strcmp(argv[i], "--kill-proc") == 0 && i + 1 < argc) {
                return kill_by_name(argv[++i]);
            } else if (strcmp(argv[i], "--unlink") == 0 && i + 1 < argc) {
                const char *up = argv[++i];
                int rc = unlink(up);
                printf("unlink(%s) rc=%d\n", up, rc);
                return 0;
            } else if (strcmp(argv[i], "--camera") == 0 && i + 1 < argc) cam_sel = argv[++i];
            else if (strcmp(argv[i], "--frames") == 0 && i + 1 < argc) want_frames = atoi(argv[++i]);
            else if (strcmp(argv[i], "--still") == 0 && i + 1 < argc) still_path = argv[++i];
            else if (strcmp(argv[i], "--movie-out") == 0 && i + 1 < argc) movie_path = argv[++i];
            else if (strcmp(argv[i], "--seconds") == 0 && i + 1 < argc) rec_seconds = atoi(argv[++i]);
            else if (strcmp(argv[i], "--timeout") == 0 && i + 1 < argc) timeout_sec = atoi(argv[++i]);
        }
        if (timeout_sec < 3) timeout_sec = 3;
        if (rec_seconds < 1) rec_seconds = 1;

        AVAuthorizationStatus auth = [AVCaptureDevice authorizationStatusForMediaType:AVMediaTypeVideo];
        printf("camera_avtest: authStatus=%ld\n", (long)auth);

        NSArray<AVCaptureDeviceType> *types = @[
            AVCaptureDeviceTypeBuiltInWideAngleCamera,
            AVCaptureDeviceTypeBuiltInUltraWideCamera,
        ];
        AVCaptureDeviceDiscoverySession *disc =
            [AVCaptureDeviceDiscoverySession discoverySessionWithDeviceTypes:types
                                                                   mediaType:AVMediaTypeVideo
                                                                    position:AVCaptureDevicePositionUnspecified];
        NSArray<AVCaptureDevice *> *devices = disc.devices;
        printf("camera_avtest: discovered %lu video device(s)\n", (unsigned long)devices.count);
        for (AVCaptureDevice *d in devices) {
            printf("  %s [%s] (%s) pos=%ld formats=%lu\n",
                   d.localizedName.UTF8String, d.deviceType.UTF8String,
                   d.uniqueID.UTF8String, (long)d.position, (unsigned long)d.formats.count);
        }
        if (want_frames == 0 && still_path == NULL && movie_path == NULL) {
            return devices.count > 0 ? 0 : 1;
        }
        AVCaptureDevice *dev = pick_device(cam_sel, devices);
        if (dev == nil) {
            printf("camera_avtest: FAIL no device for %s\n", cam_sel);
            return 1;
        }
        printf("camera_avtest: using %s (%s)\n", dev.localizedName.UTF8String, cam_sel);

        NSError *err = nil;
        AVCaptureSession *session = [[AVCaptureSession alloc] init];
        [session beginConfiguration];
        if ([session canSetSessionPreset:AVCaptureSessionPreset1280x720]) {
            session.sessionPreset = AVCaptureSessionPreset1280x720;
        } else if ([session canSetSessionPreset:AVCaptureSessionPresetHigh]) {
            session.sessionPreset = AVCaptureSessionPresetHigh;
        }
        printf("camera_avtest: preset=%s\n", session.sessionPreset.UTF8String);

        AVCaptureDeviceInput *input = [AVCaptureDeviceInput deviceInputWithDevice:dev error:&err];
        if (input == nil || ![session canAddInput:input]) {
            printf("camera_avtest: FAIL input: %s\n", err ? err.description.UTF8String : "cannot add");
            [session commitConfiguration];
            return 1;
        }
        [session addInput:input];

        AVCaptureVideoDataOutput *vout = nil;
        PkrPreviewDelegate *vdel = nil;
        if (want_frames > 0) {
            vout = [[AVCaptureVideoDataOutput alloc] init];
            vout.alwaysDiscardsLateVideoFrames = YES;
            vout.videoSettings = @{ (id)kCVPixelBufferPixelFormatTypeKey: @(kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange) };
            vdel = [[PkrPreviewDelegate alloc] init];
            vdel.target = want_frames;
            vdel.done = dispatch_semaphore_create(0);
            dispatch_queue_t q = dispatch_queue_create("pkr.cam.preview", DISPATCH_QUEUE_SERIAL);
            [vout setSampleBufferDelegate:vdel queue:q];
            BOOL can = [session canAddOutput:vout];
            printf("camera_avtest: canAddVideoOutput=%d\n", can);
            if (can) [session addOutput:vout];
        }

        AVCapturePhotoOutput *pout = nil;
        if (still_path != NULL) {
            pout = [[AVCapturePhotoOutput alloc] init];
            BOOL can = [session canAddOutput:pout];
            printf("camera_avtest: canAddPhotoOutput=%d\n", can);
            if (can) [session addOutput:pout];
            else { printf("camera_avtest: FAIL cannot add photo output\n"); [session commitConfiguration]; return 1; }
        }

        AVCaptureMovieFileOutput *mout = nil;
        if (movie_path != NULL) {
            mout = [[AVCaptureMovieFileOutput alloc] init];
            BOOL can = [session canAddOutput:mout];
            printf("camera_avtest: canAddMovieOutput=%d\n", can);
            if (can) [session addOutput:mout];
            else { printf("camera_avtest: FAIL cannot add movie output\n"); [session commitConfiguration]; return 1; }
        }
        [session commitConfiguration];

        NSNotificationCenter *nc = [NSNotificationCenter defaultCenter];
        [nc addObserverForName:AVCaptureSessionRuntimeErrorNotification object:session queue:nil
                    usingBlock:^(NSNotification *n) {
            NSError *re = n.userInfo[AVCaptureSessionErrorKey];
            printf("camera_avtest: RUNTIME_ERROR: %s\n", re ? re.description.UTF8String : "unknown");
        }];
        [nc addObserverForName:AVCaptureSessionWasInterruptedNotification object:session queue:nil
                    usingBlock:^(NSNotification *n) {
            NSNumber *rr = n.userInfo[AVCaptureSessionInterruptionReasonKey];
            printf("camera_avtest: INTERRUPTED: reason=%ld\n", rr ? (long)rr.integerValue : -1L);
        }];
        [nc addObserverForName:AVCaptureSessionDidStartRunningNotification object:session queue:nil
                    usingBlock:^(NSNotification *n) {
            (void)n;
            printf("camera_avtest: DID_START_RUNNING\n");
        }];

        printf("camera_avtest: calling startRunning...\n");
        [session startRunning];
        printf("camera_avtest: startRunning returned, isRunning=%d interrupted=%d\n",
               session.isRunning, session.isInterrupted);
        int rc = 0;

        if (vdel != nil) {
            long w = dispatch_semaphore_wait(vdel.done,
                dispatch_time(DISPATCH_TIME_NOW, (int64_t)timeout_sec * NSEC_PER_SEC));
            printf("PREVIEW_%s cam=%s frames=%d/%d %dx%d meanY=%.1f\n",
                   (w == 0 && vdel.count >= want_frames) ? "PASS" : "FAIL",
                   cam_sel, vdel.count, want_frames, vdel.lastW, vdel.lastH, vdel.lastMeanY);
            if (w != 0 || vdel.count < want_frames) rc = 2;
        } else {
            sleep(1);
        }

        if (pout != nil && (vdel == nil || vdel.count > 0)) {
            PkrPhotoDelegate *pdel = [[PkrPhotoDelegate alloc] init];
            pdel.outPath = [NSString stringWithUTF8String:still_path];
            pdel.done = dispatch_semaphore_create(0);
            AVCapturePhotoSettings *ps = [AVCapturePhotoSettings photoSettingsWithFormat:@{
                AVVideoCodecKey: AVVideoCodecTypeJPEG
            }];
            printf("camera_avtest: triggering capturePhotoWithSettings...\n");
            [pout capturePhotoWithSettings:ps delegate:pdel];
            long w = dispatch_semaphore_wait(pdel.done,
                dispatch_time(DISPATCH_TIME_NOW, (int64_t)timeout_sec * NSEC_PER_SEC));
            printf("STILL_%s cam=%s bytes=%llu path=%s\n",
                   (w == 0 && pdel.ok && pdel.bytes > 0) ? "PASS" : "FAIL",
                   cam_sel, pdel.bytes, still_path);
            if (w != 0 || !pdel.ok || pdel.bytes == 0) rc = 3;
        }

        if (mout != nil) {
            unlink(movie_path);
            NSURL *url = [NSURL fileURLWithPath:[NSString stringWithUTF8String:movie_path]];
            PkrMovieDelegate *mdel = [[PkrMovieDelegate alloc] init];
            mdel.done = dispatch_semaphore_create(0);
            printf("camera_avtest: starting movie recording...\n");
            [mout startRecordingToOutputFileURL:url recordingDelegate:mdel];
            sleep((unsigned)rec_seconds);
            [mout stopRecording];
            long w = dispatch_semaphore_wait(mdel.done,
                dispatch_time(DISPATCH_TIME_NOW, (int64_t)timeout_sec * NSEC_PER_SEC));
            struct stat st;
            unsigned long long sz = (stat(movie_path, &st) == 0) ? (unsigned long long)st.st_size : 0ULL;
            printf("MOVIE_%s cam=%s bytes=%llu sec=%d path=%s\n",
                   (w == 0 && mdel.ok && sz > 0) ? "PASS" : "FAIL",
                   cam_sel, sz, rec_seconds, movie_path);
            if (w != 0 || !mdel.ok || sz == 0) rc = 4;
        }

        [session stopRunning];
        return rc;
    }
}
