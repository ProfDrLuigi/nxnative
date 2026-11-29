// PR #335's optional trilinear sampler path, exercised through the real NVN registry and GPU.
// Three solid-colour mip levels make nearest selection and linear blending observable independently
// of texture coordinates. Run once per setting because sampler launch options are cached.
#include "../nvn/nvn_mtl.m"
uint64_t g_t0_ns;
void *front_metal_layer(void) { return NULL; }
module_t *module_of(const void *p) { (void)p; return NULL; }
module_t *g_mod; int g_nmod;
void svc_thread_dump(void) {}
uint64_t now_ns(void) { return bp_now(); }
static int checks, failed;
#define CHECK(c, ...) do { checks++; if (!(c)) { failed++; fprintf(stderr, "FAIL: "); fprintf(stderr, __VA_ARGS__); fprintf(stderr, "\n"); } } while (0)

int main(void) { @autoreleasepool {
    const char *setting = getenv("DM_TRILINEAR"); int enabled = setting && atoi(setting);
    mtl_init();
    MTLTextureDescriptor *td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm width:4 height:4 mipmapped:YES];
    td.storageMode = MTLStorageModeShared; td.usage = MTLTextureUsageShaderRead;
    id<MTLTexture> tex = [g_dev newTextureWithDescriptor:td];
    CHECK(tex != nil, "mip texture");
    for (int level = 0; level < 3; level++) {
        int w = 4 >> level; uint8_t pixels[4 * 4 * 4] = {0};
        for (int i = 0; i < w * w; i++) { pixels[4 * i + level] = 255; pixels[4 * i + 3] = 255; }
        [tex replaceRegion:MTLRegionMake2D(0, 0, w, w) mipmapLevel:level withBytes:pixels bytesPerRow:w * 4];
    }
    NSString *source = @"#include <metal_stdlib>\nusing namespace metal;\nkernel void mip_sample(texture2d<float> t [[texture(0)]], sampler s [[sampler(0)]], device float4 *out [[buffer(0)]], uint i [[thread_position_in_grid]]) { out[i] = t.sample(s, float2(0.5f), level(i ? 0.75f : 0.25f)); }";
    NSError *error = nil; MTLCompileOptions *options = [MTLCompileOptions new]; options.languageVersion = MTLLanguageVersion3_2;
    id<MTLLibrary> lib = [g_dev newLibraryWithSource:source options:options error:&error];
    CHECK(lib != nil, "Metal fixture: %s", error.description.UTF8String ?: "");
    if (!lib || !tex) return 1;
    id<MTLComputePipelineState> pipe = [g_dev newComputePipelineStateWithFunction:[lib newFunctionWithName:@"mip_sample"] error:&error];
    CHECK(pipe != nil, "mip pipeline: %s", error.description.UTF8String ?: "");
    if (!pipe) return 1;
    id<MTLCommandQueue> queue = [g_dev newCommandQueue];
    for (int min = 0; min < 6; min++) for (int mag = 0; mag < 2; mag++) {
        samp_par p = {.minf = min, .magf = mag, .aniso = 1, .lod_min = 0, .lod_max = 2};
        int sid = 1 + min * 2 + mag; mtl_reg_samp(sid, &p);
        os_unfair_lock_lock(&g_rmu); id<MTLSamplerState> sampler = samp_by_id(sid); os_unfair_lock_unlock(&g_rmu);
        CHECK(sampler != nil, "sampler min=%d mag=%d", min, mag);
        if (!sampler) continue;
        id<MTLBuffer> out = [g_dev newBufferWithLength:2 * 4 * sizeof(float) options:MTLResourceStorageModeShared];
        memset(out.contents, 0xff, out.length);
        id<MTLCommandBuffer> command = [queue commandBuffer]; id<MTLComputeCommandEncoder> encoder = [command computeCommandEncoder];
        [encoder setComputePipelineState:pipe]; [encoder setTexture:tex atIndex:0]; [encoder setSamplerState:sampler atIndex:0];
        [encoder setBuffer:out offset:0 atIndex:0]; [encoder dispatchThreads:MTLSizeMake(2, 1, 1) threadsPerThreadgroup:MTLSizeMake(2, 1, 1)];
        [encoder endEncoding]; [command commit]; [command waitUntilCompleted];
        CHECK(command.status == MTLCommandBufferStatusCompleted, "GPU min=%d mag=%d: %s", min, mag, command.error.description.UTF8String ?: "");
        float *actual = out.contents; int linear_mips = min >= 4 || (enabled && min == 3);
        for (int sample = 0; sample < 2; sample++) {
            float green = min <= 1 ? 0 : linear_mips ? (sample ? 0.75f : 0.25f) : (float)sample;
            float expected[4] = {1 - green, green, 0, 1};
            for (int c = 0; c < 4; c++) CHECK(fabsf(actual[4 * sample + c] - expected[c]) < 0.015f,
                "trilinear=%d min=%d mag=%d LOD=%g channel=%d: got %g expected %g", enabled, min, mag, sample ? 0.75 : 0.25, c, actual[4 * sample + c], expected[c]);
        }
    }
    printf("trilinear: %d checks, %d failed (enabled=%d, anisotropy=%s)\n", checks, failed, enabled, getenv("DM_NVN_ANISO") ?: "unset");
    return failed != 0;
} }
