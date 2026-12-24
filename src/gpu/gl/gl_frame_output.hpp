#pragma once

// The frame the core presents on OpenGL, in one r32ui texture of exactly the output size (reallocated when the size
// changes, so Texture() may change with a frame): packed XBGR (0xAABBGGRR, alpha 0xFF), row 0 at the top, which GlBlit
// draws into the frontend's framebuffer. Three ways in:
// - Run: the generated cs_frame_output pass (crop and rotation; MakeFrameOutputParams' push block) on a frame in a
//   storage buffer: the GL VDP renderer's composite (at internal resolution N, pitch N * width; N x frames out).
// - RunRaw: a software frame (CoreWrapper::RawFrame, tightly packed XBGR) put into the output's own storage buffer,
//   then Run: the same pass as the renderer's frames, as FramePresenter::Present does on Vulkan, so the crop and
//   rotation stay in the one shader.
// - Upload: a frame already converted on the CPU (crop and rotation applied), copied in with glTexSubImage2D. Needs no
//   compute (a GL 3.3 context: the output built without it).
// DrawCrosshairs then writes the light gun crosshairs into the texture, before the blit.
//
// Every GL call goes through the output's own copy of the table it was created with and needs that table's context
// current, except at the end: the destructor deletes the objects only while the context they were created on is
// current (GlCurrentContextHandle at creation), and otherwise forgets them (that context's destruction frees them);
// Abandon forgets them without a GL call (a lost context). Each call leaves GL state bound (its program, storage
// buffer, image unit, the texture on unit 0, made active first: within the units the neutral state clears, whatever
// unit a frontend left active): ResetToNeutral (gl_state.hpp) after the frame's work.

#include "gl_functions.hpp"
#include "gl_program.hpp"

#include "gpu/common/output_policy.hpp"

#include <brimir/peripheral_input.hpp>

#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <string>

namespace brimir::gpu::gl {

class GlFrameOutput {
public:
    // The largest native frame (Run, RunRaw) and the largest output (Upload: either side up to 704, 704 x 512 pixels
    // at most, so a rotated 704 x 512 frame fits).
    static constexpr uint32_t kMaxSourceWidth = 704;
    static constexpr uint32_t kMaxSourceHeight = 512;
    // The largest internal resolution Run takes (vdp2::kMaxRenderScale).
    static constexpr uint32_t kMaxScale = 4;

    // Builds the frame output pass on the current context when `compute` (GL 4.3); check Ok(). Without, nothing is
    // created: Upload alone works. No texture until the first frame.
    explicit GlFrameOutput(const GlFunctions &gl, bool compute = true);
    // See the top of this file.
    ~GlFrameOutput();
    // The program refers to the output's table: neither copied nor moved.
    GlFrameOutput(const GlFrameOutput &) = delete;
    GlFrameOutput &operator=(const GlFrameOutput &) = delete;

    // What was asked for was built (and not abandoned); else Error() says what failed.
    bool Ok() const { return m_error.empty(); }
    std::string Error() const { return m_error; }

    // The pass on the w x h native frame at internal resolution N = settings.scale (0 is 1, at most kMaxScale) in
    // `sourceBuffer` (uint per pixel, pitch N * w: the VDP2 composite) into the texture, resized to ComputeOutputSize
    // (N x the native output). Later texelFetch, image and glTexSubImage2D accesses see the result
    // (GL_TEXTURE_FETCH_BARRIER_BIT | GL_TEXTURE_UPDATE_BARRIER_BIT); the source must already be visible to the shader
    // (the VDP2 back half's Record leaves it so). False, nothing issued, when not Ok, the source is 0, the size is 0
    // or above the largest native frame, the scale is above kMaxScale, or the texture could not be allocated
    // (GL_OUT_OF_MEMORY: no texture then).
    bool Run(GLuint sourceBuffer, uint32_t w, uint32_t h, const OutputSettings &settings);
    // A software frame (xbgr: w x h, tightly packed; native: settings.scale above 1 is refused) through Run. False for
    // a null frame and as Run.
    bool RunRaw(const uint32_t *xbgr, uint32_t w, uint32_t h, const OutputSettings &settings);
    // A converted frame (xbgr: w x h, tightly packed) into the texture, resized to w x h. False, nothing changed, for
    // a null frame, a size of 0 or above the largest output, an abandoned output, or a failed allocation.
    bool Upload(const uint32_t *xbgr, uint32_t w, uint32_t h);
    // The texture at `size` (a new one when the size differs, the old one deleted first; Run and Upload call it). False
    // on GL_OUT_OF_MEMORY (no texture then). The size must be one ComputeOutputSize gives (at most kMaxScale): no bound
    // is checked.
    bool Fit(OutputSize size);

    // The texture holding the last frame (0 before one, after a failed allocation or Abandon) and its size.
    GLuint Texture() const { return m_texture; }
    OutputSize Size() const { return m_size; }
    // Textures made since creation (every Fit that made one).
    uint64_t TexturesCreated() const { return m_texturesCreated; }

    // Forgets every object without a GL call (its context is lost): the output is no longer Ok() and its destructor
    // makes no GL call.
    void Abandon();

    // Where the output logs (GL error flags other than GL_OUT_OF_MEMORY it took after an allocation: once); stderr
    // when unset.
    void SetLog(std::function<void(const std::string &)> log) { m_log = std::move(log); }

private:
    void Destroy();
    // Takes the GL error flags set (16 at most: a lost context may keep answering one): whether one was
    // GL_OUT_OF_MEMORY. The others are not the allocation's (the caller should have taken a frontend's before its
    // frame work): logged, the first time only.
    bool TakeOutOfMemory();

    GlFunctions m_gl; // before the program, which refers to it
    void *m_context = nullptr;
    bool m_abandoned = false;
    std::string m_error;
    std::function<void(const std::string &)> m_log;
    bool m_otherErrorsLogged = false;
    std::unique_ptr<GlProgram> m_program;
    GLuint m_texture = 0;
    OutputSize m_size;
    uint64_t m_texturesCreated = 0;
    GLuint m_source = 0; // RunRaw's frames: re-specified with each one
};

// The light gun crosshairs (brimir::CrosshairRects' rectangles, outline first, 0x00RRGGBB) written into `texture`, the
// frame output's w x h texture, in order, before the blit: the marks the Vulkan output copies into its image and the
// software frame gets (DrawCrosshair). Each rectangle is a glTexSubImage2D of its colour from client memory (GL 4.3 has
// no glClearTexSubImage; a handful of small rectangles a frame), clipped to w x h. After Run, whose barrier orders the
// pass's writes before these; leaves `texture` bound on unit 0, made active.
void DrawCrosshairs(const GlFunctions &gl, GLuint texture, std::span<const OverlayRect> rects, uint32_t w, uint32_t h);

} // namespace brimir::gpu::gl
