#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#include <stdio.h>

int main(void) {
    @autoreleasepool {
        id<MTLDevice> dev = MTLCreateSystemDefaultDevice();
        if (!dev) { printf("trn_air_test: no MTLDevice\n"); return 1; }
        NSError *err = nil;
        NSString *path = @"/annibale/fw/trn_processor_air2.metallib";
        id<MTLLibrary> lib = [dev newLibraryWithFile:path error:&err];
        if (!lib) {
            printf("trn_air_test: load failed: %s\n", err ? [[err description] UTF8String] : "nil");
            return 2;
        }
        id<MTLFunction> vfn = [lib newFunctionWithName:@"pro_texture_vertex"];
        id<MTLFunction> ffn = [lib newFunctionWithName:@"frag_common_shader_plane_count_2"];
        printf("trn_air_test: lib=%s vfn=%d ffn=%d funcs=%lu\n",
               [path UTF8String], vfn != nil, ffn != nil, (unsigned long)[[lib functionNames] count]);
        if (!vfn || !ffn) return 3;
        MTLRenderPipelineDescriptor *desc = [[MTLRenderPipelineDescriptor alloc] init];
        desc.vertexFunction = vfn;
        desc.fragmentFunction = ffn;
        desc.colorAttachments[0].pixelFormat = MTLPixelFormatBGRA8Unorm;
        id<MTLRenderPipelineState> pso = [dev newRenderPipelineStateWithDescriptor:desc error:&err];
        printf("trn_air_test: PSO=%s err=%s\n", pso ? "OK" : "FAIL", err ? [[err description] UTF8String] : "none");
        return pso ? 0 : 4;
    }
}
