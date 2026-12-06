#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#include <stdio.h>

struct air_test_case {
    const char *path;
    const char *vfn;
    const char *ffn;
    const char *cfn;
};

static const struct air_test_case kCases[] = {
    { "/annibale/share/aweme-metal/trn_processor.metallib", "pro_texture_vertex", "frag_common_shader_plane_count_2", NULL },
    { "/annibale/share/aweme-metal/processor.metallib", "pro_texture_vertex", "pro_fragment", "pro_rgb_nv12_compute_ypass" },
    { "/annibale/share/aweme-metal/ttplayer.metallib", "texture_vertex", "texture_fragment", "y_tofloatbuffer" },
    { "/annibale/share/aweme-metal/IESLiveResource_douyin_local.bundle/file/linkmic/IESSCDefault.metallib", NULL, "iesscBottomMaskFragment", NULL },
    { "/annibale/share/aweme-metal/IESLiveVideoGift.bundle/default.metallib", "vertexShader", "maskFragmentShaderV2", NULL },
    { "/annibale/share/aweme-metal/hydra_lite.metallib", NULL, NULL, "denoise_v4" },
    { "/annibale/share/aweme-metal/bmf_hydra_lite.metallib", NULL, NULL, "denoise_v6_enforce" },
    { "/annibale/share/aweme-metal/bmf_hydra/hydra.metallib", NULL, NULL, "sr_raisr_20x_roi" },
    { "/annibale/share/aweme-metal/vhdr.bundle/vhdr.metallib", NULL, NULL, "kernel105" },
    { "/annibale/share/aweme-metal/umvfi.bundle/umvfi.metallib", NULL, NULL, "kernel000" },
};

static int test_one(id<MTLDevice> dev, const struct air_test_case *tc) {
    NSError *err = nil;
    NSString *path = [NSString stringWithUTF8String:tc->path];
    id<MTLLibrary> lib = [dev newLibraryWithURL:[NSURL fileURLWithPath:path] error:&err];
    if (!lib) {
        printf("LOAD FAIL %s: %s\n", tc->path, err ? [[err description] UTF8String] : "nil");
        return 1;
    }
    NSArray<NSString *> *names = [lib functionNames];
    printf("LIB %s funcs=%lu", tc->path, (unsigned long)[names count]);
    int fail = 0;
    if (tc->vfn && tc->ffn) {
        id<MTLFunction> vf = [lib newFunctionWithName:[NSString stringWithUTF8String:tc->vfn]];
        id<MTLFunction> ff = [lib newFunctionWithName:[NSString stringWithUTF8String:tc->ffn]];
        MTLRenderPipelineDescriptor *d = [[MTLRenderPipelineDescriptor alloc] init];
        d.vertexFunction = vf;
        d.fragmentFunction = ff;
        d.colorAttachments[0].pixelFormat = MTLPixelFormatBGRA8Unorm;
        err = nil;
        id<MTLRenderPipelineState> pso = [dev newRenderPipelineStateWithDescriptor:d error:&err];
        printf(" RPSO(%s+%s)=%s", tc->vfn, tc->ffn, pso ? "OK" : "FAIL");
        if (!pso) { printf(" err=%s", err ? [[err description] UTF8String] : "nil"); fail = 1; }
    } else if (tc->ffn) {
        id<MTLFunction> ff = [lib newFunctionWithName:[NSString stringWithUTF8String:tc->ffn]];
        printf(" FFN(%s)=%s", tc->ffn, ff ? "OK" : "MISSING");
        if (!ff) fail = 1;
    }
    if (tc->cfn) {
        id<MTLFunction> cf = [lib newFunctionWithName:[NSString stringWithUTF8String:tc->cfn]];
        err = nil;
        id<MTLComputePipelineState> cps = cf ? [dev newComputePipelineStateWithFunction:cf error:&err] : nil;
        printf(" CPSO(%s)=%s", tc->cfn, cps ? "OK" : "FAIL");
        if (!cps) { printf(" err=%s", err ? [[err description] UTF8String] : "nil"); fail = 1; }
    }
    printf("\n");
    return fail;
}

int main(void) {
    @autoreleasepool {
        id<MTLDevice> dev = MTLCreateSystemDefaultDevice();
        if (!dev) { printf("no MTLDevice\n"); return 1; }
        int fails = 0;
        for (unsigned i = 0; i < sizeof(kCases) / sizeof(kCases[0]); i++) {
            fails += test_one(dev, &kCases[i]);
        }
        printf("TOTAL FAILS=%d\n", fails);
        return fails ? 2 : 0;
    }
}
