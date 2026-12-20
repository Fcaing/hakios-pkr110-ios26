#import <Foundation/Foundation.h>
#import <CoreFoundation/CoreFoundation.h>
#import <CoreMedia/CoreMedia.h>
#import <Metal/Metal.h>
#import <VideoToolbox/VideoToolbox.h>
#include <dirent.h>
#include <stdio.h>
#include <sys/stat.h>

static void
list_dir(const char *path)
{
	DIR *d = opendir(path);
	printf("dir %s:", path);
	if (!d) {
		printf(" <open failed>\n");
		return;
	}
	struct dirent *de;
	while ((de = readdir(d)) != NULL) {
		if (de->d_name[0] == '.' && (de->d_name[1] == '\0' || (de->d_name[1] == '.' && de->d_name[2] == '\0'))) {
			continue;
		}
		printf(" %s", de->d_name);
	}
	closedir(d);
	printf("\n");
}

int
main(void)
{
	@autoreleasepool {
		printf("=== vt_codec_audit (PKR110 Stage 4.0) ===\n");
		list_dir("/System/Library/VideoDecoders");
		list_dir("/System/Library/VideoEncoders");

		static const struct {
			const char *name;
			CMVideoCodecType cc;
		} decs[] = {
			{ "avc1", kCMVideoCodecType_H264 },
			{ "hvc1", kCMVideoCodecType_HEVC },
			{ "hev1", (CMVideoCodecType)'hev1' },
			{ "vp09", (CMVideoCodecType)'vp09' },
			{ "av01", (CMVideoCodecType)'av01' },
			{ "mp4v", kCMVideoCodecType_MPEG4Video },
			{ "apcn", (CMVideoCodecType)'apcn' },
		};
		for (size_t i = 0; i < sizeof(decs) / sizeof(decs[0]); i++) {
			Boolean hw = VTIsHardwareDecodeSupported(decs[i].cc);
			VTDecompressionSessionRef sess = NULL;
			CMVideoFormatDescriptionRef fmt = NULL;
			OSStatus fmtSt = CMVideoFormatDescriptionCreate(kCFAllocatorDefault, decs[i].cc, 1280, 720, NULL, &fmt);
			OSStatus sesSt = -1;
			CFStringRef decId = NULL;
			if (fmtSt == noErr && fmt != NULL) {
				sesSt = VTDecompressionSessionCreate(kCFAllocatorDefault, fmt, NULL, NULL, NULL, &sess);
				if (sesSt == noErr && sess != NULL) {
					(void)VTSessionCopyProperty(sess, CFSTR("DecoderID"), kCFAllocatorDefault, &decId);
					VTDecompressionSessionInvalidate(sess);
					CFRelease(sess);
				}
				CFRelease(fmt);
			}
			const char *did = decId ? [(__bridge NSString *)decId UTF8String] : "<none>";
			printf("DEC %-4s hw=%d sesSt=%d decId=%s\n", decs[i].name, hw ? 1 : 0, (int)sesSt, did);
			if (decId) CFRelease(decId);
		}

		CFArrayRef encList = NULL;
		OSStatus elSt = VTCopyVideoEncoderList(NULL, &encList);
		printf("VTCopyVideoEncoderList st=%d count=%ld\n",
		    (int)elSt, encList ? (long)CFArrayGetCount(encList) : 0L);
		if (encList) {
			NSArray *arr = (__bridge NSArray *)encList;
			for (NSDictionary *d in arr) {
				NSString *eid = d[@"EncoderID"] ?: @"";
				NSString *name = d[@"EncoderName"] ?: d[@"DisplayName"] ?: @"";
				NSNumber *ct = d[@"CodecType"];
				NSNumber *hw = d[@"IsHardwareAccelerated"];
				uint32_t c = ct ? [ct unsignedIntValue] : 0;
				char fc[5] = {
					(char)((c >> 24) & 0xff), (char)((c >> 16) & 0xff),
					(char)((c >> 8) & 0xff), (char)(c & 0xff), 0
				};
				printf("  ENC fourcc=%s hw=%d id=%s name=%s\n",
				    fc, hw ? [hw intValue] : -1,
				    [eid UTF8String], [name UTF8String]);
			}
			CFRelease(encList);
		}

		id<MTLDevice> dev = MTLCreateSystemDefaultDevice();
		printf("MTLDevice=%s\n", dev ? [[dev name] UTF8String] : "<nil>");
		NSString *av1Path = @"/System/Library/VideoDecoders/AV1SW.metallib";
		struct stat av1St;
		if (stat([av1Path UTF8String], &av1St) != 0) {
			printf("AV1SW.metallib: missing (%s)\n", [av1Path UTF8String]);
		} else if (!dev) {
			printf("AV1SW.metallib: size=%lldB but no MTLDevice\n", (long long)av1St.st_size);
		} else {
			NSError *err = nil;
			id<MTLLibrary> lib = [dev newLibraryWithURL:[NSURL fileURLWithPath:av1Path] error:&err];
			if (!lib) {
				printf("AV1SW.metallib load FAIL: %s\n", err ? [[err localizedDescription] UTF8String] : "?");
			} else {
				NSArray<NSString *> *fns = [lib functionNames];
				int okCount = 0, failCount = 0, tested = 0;
				for (NSString *fnName in fns) {
					id<MTLFunction> fn = [lib newFunctionWithName:fnName];
					if (fn && [fn functionType] == MTLFunctionTypeKernel) {
						NSError *pErr = nil;
						id<MTLComputePipelineState> pso = [dev newComputePipelineStateWithFunction:fn error:&pErr];
						if (pso) okCount++;
						else {
							failCount++;
							printf("  AV1SW kernel FAIL %s: %s\n", [fnName UTF8String],
							    pErr ? [[pErr localizedDescription] UTF8String] : "?");
						}
						tested++;
					}
				}
				printf("AV1SW.metallib: size=%lldB total_fns=%lu compute_tested=%d ok=%d fail=%d\n",
				    (long long)av1St.st_size, (unsigned long)[fns count], tested, okCount, failCount);
			}
		}
		return 0;
	}
}
