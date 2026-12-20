#import <AVFoundation/AVFoundation.h>
#import <CoreVideo/CoreVideo.h>
#import <VideoToolbox/VideoToolbox.h>
#include <dlfcn.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static void fill_pb(CVPixelBufferRef pb, OSType pixFmt, int w, int h, int frame_idx) {
    CVPixelBufferLockBaseAddress(pb, 0);
    uint8_t *y = (uint8_t *)CVPixelBufferGetBaseAddressOfPlane(pb, 0);
    size_t ybpr = CVPixelBufferGetBytesPerRowOfPlane(pb, 0);
    uint8_t *uv = (uint8_t *)CVPixelBufferGetBaseAddressOfPlane(pb, 1);
    size_t uvbpr = CVPixelBufferGetBytesPerRowOfPlane(pb, 1);
    if (pixFmt == kCVPixelFormatType_420YpCbCr10BiPlanarVideoRange) {
        for (int r = 0; r < h; r++) {
            uint16_t *row = (uint16_t *)(y + r * ybpr);
            uint16_t val = (uint16_t)((64 + ((r + frame_idx * 8) & 255) * 3) << 6);
            for (int c = 0; c < w; c++) row[c] = val;
        }
        for (int r = 0; r < h / 2; r++) {
            uint16_t *row = (uint16_t *)(uv + r * uvbpr);
            for (int c = 0; c < w; c++) row[c] = (uint16_t)(512 << 6);
        }
    } else {
        for (int r = 0; r < h; r++) {
            memset(y + r * ybpr, (uint8_t)(32 + ((r + frame_idx * 4) % 180)), w);
        }
        for (int r = 0; r < h / 2; r++) {
            memset(uv + r * uvbpr, 128, w);
        }
    }
    CVPixelBufferUnlockBaseAddress(pb, 0);
}

static void attach_hlg(CVPixelBufferRef pb) {
    CVBufferSetAttachment(pb, CFSTR("CVImageBufferColorPrimaries"), CFSTR("ITU_R_2020"), kCVAttachmentMode_ShouldPropagate);
    CVBufferSetAttachment(pb, CFSTR("CVImageBufferTransferFunction"), CFSTR("ITU_R_2100_HLG"), kCVAttachmentMode_ShouldPropagate);
    CVBufferSetAttachment(pb, CFSTR("CVImageBufferYCbCrMatrix"), CFSTR("ITU_R_2020"), kCVAttachmentMode_ShouldPropagate);
}

struct passthrough_ctx {
    __unsafe_unretained NSMutableArray *samples;
    int encoded;
    int errors;
};

static void pt_cb(void *refCon, void *sourceFrameRefCon, OSStatus status, VTEncodeInfoFlags flags, CMSampleBufferRef sbuf) {
    (void)sourceFrameRefCon;
    (void)flags;
    struct passthrough_ctx *ctx = (struct passthrough_ctx *)refCon;
    if (status != noErr || !sbuf) {
        fprintf(stderr, "pt_cb error status=%d sbuf=%p\n", (int)status, sbuf);
        ctx->errors++;
        return;
    }
    [ctx->samples addObject:(__bridge id)sbuf];
    ctx->encoded++;
}

static int encode_passthrough(const char *mode, NSString *outPath, int w, int h, int fps, int frames, OSType pixFmt, bool is_hevc, bool is_hlg) {
    NSMutableArray *samples = [NSMutableArray arrayWithCapacity:(NSUInteger)frames];
    struct passthrough_ctx ctx = { .samples = samples, .encoded = 0, .errors = 0 };
    VTCompressionSessionRef sess = NULL;
    CMVideoCodecType codec = is_hevc ? kCMVideoCodecType_HEVC : kCMVideoCodecType_H264;
    NSDictionary *pbSpec = @{
        (id)kCVPixelBufferPixelFormatTypeKey: @(pixFmt),
        (id)kCVPixelBufferWidthKey: @(w),
        (id)kCVPixelBufferHeightKey: @(h),
        (id)kCVPixelBufferIOSurfacePropertiesKey: @{},
    };
    OSStatus st = VTCompressionSessionCreate(NULL, w, h, codec, NULL,
                                             (__bridge CFDictionaryRef)pbSpec, NULL,
                                             pt_cb, &ctx, &sess);
    if (st != noErr || !sess) {
        fprintf(stderr, "pt VTCompressionSessionCreate(%s) failed: %d\n", mode, (int)st);
        return 1;
    }
    int32_t kf = 15, br = is_hlg ? 3500000 : (is_hevc ? 2500000 : 3000000);
    CFNumberRef kfNum = CFNumberCreate(NULL, kCFNumberSInt32Type, &kf);
    CFNumberRef brNum = CFNumberCreate(NULL, kCFNumberSInt32Type, &br);
    VTSessionSetProperty(sess, kVTCompressionPropertyKey_MaxKeyFrameInterval, kfNum);
    VTSessionSetProperty(sess, kVTCompressionPropertyKey_AverageBitRate, brNum);
    VTSessionSetProperty(sess, kVTCompressionPropertyKey_AllowFrameReordering, kCFBooleanFalse);
    if (is_hevc) {
        VTSessionSetProperty(sess, kVTCompressionPropertyKey_ProfileLevel,
                             is_hlg ? kVTProfileLevel_HEVC_Main10_AutoLevel : kVTProfileLevel_HEVC_Main_AutoLevel);
    }
    if (is_hlg) {
        VTSessionSetProperty(sess, kVTCompressionPropertyKey_ColorPrimaries, CFSTR("ITU_R_2020"));
        VTSessionSetProperty(sess, kVTCompressionPropertyKey_TransferFunction, CFSTR("ITU_R_2100_HLG"));
        VTSessionSetProperty(sess, kVTCompressionPropertyKey_YCbCrMatrix, CFSTR("ITU_R_2020"));
    }
    CFRelease(kfNum);
    CFRelease(brNum);
    st = VTCompressionSessionPrepareToEncodeFrames(sess);
    if (st != noErr) {
        fprintf(stderr, "pt Prepare(%s) failed: %d\n", mode, (int)st);
        VTCompressionSessionInvalidate(sess);
        CFRelease(sess);
        return 1;
    }

    for (int i = 0; i < frames; i++) {
        CVPixelBufferRef pb = NULL;
        CVReturn cr = CVPixelBufferCreate(NULL, w, h, pixFmt, (__bridge CFDictionaryRef)pbSpec, &pb);
        if (cr != kCVReturnSuccess || !pb) {
            fprintf(stderr, "pt CVPixelBufferCreate(%s) fail frame=%d cr=%d\n", mode, i, (int)cr);
            return 1;
        }
        if (is_hlg) attach_hlg(pb);
        fill_pb(pb, pixFmt, w, h, i);
        CMTime pts = CMTimeMake(i, fps);
        CMTime dur = CMTimeMake(1, fps);
        st = VTCompressionSessionEncodeFrame(sess, pb, pts, dur, NULL, NULL, NULL);
        CVPixelBufferRelease(pb);
        if (st != noErr) {
            fprintf(stderr, "pt encode(%s) frame=%d fail=%d\n", mode, i, (int)st);
            return 1;
        }
    }
    VTCompressionSessionCompleteFrames(sess, kCMTimeInvalid);
    VTCompressionSessionInvalidate(sess);
    CFRelease(sess);

    if (ctx.errors > 0 || samples.count == 0) {
        fprintf(stderr, "pt(%s) encoded=%lu errors=%d\n", mode, (unsigned long)samples.count, ctx.errors);
        return 1;
    }

    CMSampleBufferRef first = (__bridge CMSampleBufferRef)samples[0];
    CMFormatDescriptionRef fmt = CMSampleBufferGetFormatDescription(first);
    if (!fmt) {
        fprintf(stderr, "pt(%s) missing format description\n", mode);
        return 1;
    }

    [[NSFileManager defaultManager] removeItemAtPath:outPath error:nil];
    NSError *err = nil;
    AVAssetWriter *writer = [[AVAssetWriter alloc] initWithURL:[NSURL fileURLWithPath:outPath]
                                                      fileType:AVFileTypeMPEG4 error:&err];
    if (!writer || err) {
        fprintf(stderr, "pt writer init err: %s\n", err.localizedDescription.UTF8String ?: "?");
        return 1;
    }
    AVAssetWriterInput *input = [AVAssetWriterInput assetWriterInputWithMediaType:AVMediaTypeVideo
                                                                   outputSettings:nil
                                                                 sourceFormatHint:fmt];
    input.expectsMediaDataInRealTime = NO;
    if (![writer canAddInput:input]) {
        fprintf(stderr, "pt(%s) cannot add input with sourceFormatHint\n", mode);
        return 1;
    }
    [writer addInput:input];
    if (![writer startWriting]) {
        fprintf(stderr, "pt(%s) startWriting err: domain=%s code=%ld desc=%s\n", mode,
                writer.error.domain.UTF8String ?: "?", (long)writer.error.code,
                writer.error.localizedDescription.UTF8String ?: "?");
        return 1;
    }
    [writer startSessionAtSourceTime:kCMTimeZero];

    for (NSUInteger idx = 0; idx < samples.count; idx++) {
        CMSampleBufferRef sbuf = (__bridge CMSampleBufferRef)samples[idx];
        while (!input.isReadyForMoreMediaData) { usleep(1000); }
        if (![input appendSampleBuffer:sbuf]) {
            fprintf(stderr, "pt(%s) appendSampleBuffer %lu failed: domain=%s code=%ld desc=%s\n",
                    mode, (unsigned long)idx, writer.error.domain.UTF8String ?: "?",
                    (long)writer.error.code, writer.error.localizedDescription.UTF8String ?: "?");
            return 1;
        }
    }
    [input markAsFinished];
    dispatch_semaphore_t sem = dispatch_semaphore_create(0);
    [writer finishWritingWithCompletionHandler:^{ dispatch_semaphore_signal(sem); }];
    dispatch_semaphore_wait(sem, DISPATCH_TIME_FOREVER);
    if (writer.status != AVAssetWriterStatusCompleted) {
        fprintf(stderr, "pt(%s) finish fail: domain=%s code=%ld desc=%s\n", mode,
                writer.error.domain.UTF8String ?: "?", (long)writer.error.code,
                writer.error.localizedDescription.UTF8String ?: "?");
        return 1;
    }
    printf("video_mkclip OK mode=%s frames=%lu path=passthrough\n", mode, (unsigned long)samples.count);
    return 0;
}

int main(int argc, char **argv) {
    @autoreleasepool {
        if (argc >= 2 && strcmp(argv[1], "--rm") == 0) {
            int rc = 0;
            for (int i = 2; i < argc; i++) {
                if (unlink(argv[i]) != 0) {
                    perror(argv[i]);
                    rc = 1;
                }
            }
            return rc;
        }
        if (argc != 3) {
            fprintf(stderr, "usage: video_mkclip <h264|hevc8|hevc10_hlg> <out.mp4>\n");
            return 2;
        }
        void *vt = dlopen("/annibale/lib/libannibale-vt.dylib", RTLD_NOW);
        if (!vt) {
            fprintf(stderr, "dlopen libannibale-vt.dylib failed: %s\n", dlerror() ?: "?");
        }
        const char *mode = argv[1];
        NSString *outPath = [NSString stringWithUTF8String:argv[2]];
        int w = 1280, h = 720, fps = 30, frames = 30;
        OSType pixFmt = kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange;
        bool is_hevc = false, is_hlg = false;
        if (strcmp(mode, "h264") == 0) {
        } else if (strcmp(mode, "hevc8") == 0) {
            is_hevc = true;
        } else if (strcmp(mode, "hevc10_hlg") == 0) {
            is_hevc = true;
            is_hlg = true;
            pixFmt = kCVPixelFormatType_420YpCbCr10BiPlanarVideoRange;
        } else {
            fprintf(stderr, "unknown mode: %s\n", mode);
            return 2;
        }
        return encode_passthrough(mode, outPath, w, h, fps, frames, pixFmt, is_hevc, is_hlg);
    }
}
