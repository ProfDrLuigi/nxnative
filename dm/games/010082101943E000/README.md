# Sir Happenlance (`010082101943E000`)

Update 1.1.0 (`v65536`), AArch64, SDK 14. The game creates a desktop OpenGL 3.3 EGL context. Its packaged shader files are source fragments to which the game adds a GLSL version and defines at run time. Two of the eight files translated under the offline default dialect, but none of those keys were used in the title screen; the original app presented black frames and skipped all its draw calls.

## Shaders and host

The [capture list](gl_capture.tsv) registers the nine complete stage hashes observed during startup with the 1.1.0 build. Capture is required even though the RomFS holds `.vert` and `.frag` files. The fragment sources have variable sampler-array indices into 32-element banks; the vertex stage uses an instanced matrix input. [Dynamic sampler array indices](../../../docs/reference/rendering.md#desktop-glsl-dynamic-sampler-array-indices) and [matrix vertex inputs](../../../docs/reference/rendering.md#gl-matrix-vertex-inputs) describe the general fixes. The sprite renderer binds its integer texture selector with GL_FLOAT even though the stored 32-bit words are integer indices; [the matching Metal integer format](../../../docs/reference/rendering.md#gl-integer-vertex-inputs-bound-as-float-words) preserves those bits. The GL layer also answers the renderer's sampler binding, polygon mode and clip origin queries.

Only the nine exact runtime stages are required by the tested startup; two additional packaged vertex fragments translate offline. Five failing packaged fragments are contained in the translated runtime stages. An unobserved overdraw fragment remains unverified; a complete run through every level is not established.

## Validation

Mac (Apple M4 Max, Metal HUD enabled, Metal 4.0, macOS 26.6 deployment target): title art, chapter menu, and the opening Awakening level render rather than a black screen. The packaged app ran past 1,200 frames with no missing shader, failed pipeline or other red GL log line in the final smoke test. The GL translator's synthetic tests and GL import/Metal host tests pass. No iOS device test was performed.
