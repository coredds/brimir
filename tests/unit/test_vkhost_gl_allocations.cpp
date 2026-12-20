// brimir_vkhost --opengl's allocation faults and the core's GL memory (tools/vkhost/gl_allocations.hpp GlAllocations,
// behind GlProvider's wrapped glBufferData, glTexStorage2D/3D and glTexImage2D, glDeleteBuffers and glDeleteTextures).
#include "catch_amalgamated.hpp"

#include "../../tools/vkhost/gl_allocations.hpp"

#include <string>

using vkhost::GlAllocations;
using Object = GlAllocations::Object;

namespace {

constexpr uint64_t kMiB = uint64_t{1} << 20;

} // namespace

TEST_CASE("GL allocations: the live bytes, the peak and the count over allocations and deletes", "[vkhost]") {
    GlAllocations allocations;
    // A buffer and a texture with the same name are two objects
    CHECK(allocations.Allocate("glBufferData", Object::Buffer, 1, 3 * kMiB, 0, 0, false).empty());
    CHECK(allocations.Allocate("glTexStorage2D", Object::Texture, 1, 5 * kMiB, 640, 2048, false).empty());
    CHECK(allocations.Live() == 8 * kMiB);
    CHECK(allocations.Peak() == 8 * kMiB);
    CHECK(allocations.Allocations() == 2);

    const unsigned one = 1;
    allocations.Delete(Object::Buffer, 1, &one);
    CHECK(allocations.Live() == 5 * kMiB);
    CHECK(allocations.Peak() == 8 * kMiB);
    CHECK(allocations.Allocations() == 2);
    CHECK(allocations.Failed() == 0);
    CHECK_FALSE(allocations.TakeInjectedOutOfMemory());
}

TEST_CASE("GL allocations: a re-specification replaces the object's bytes", "[vkhost]") {
    GlAllocations allocations;
    CHECK(allocations.Allocate("glBufferData", Object::Buffer, 2, 10 * kMiB, 0, 0, false).empty());
    CHECK(allocations.Allocate("glBufferData", Object::Buffer, 2, 4 * kMiB, 0, 0, false).empty());
    CHECK(allocations.Live() == 4 * kMiB);
    CHECK(allocations.Peak() == 10 * kMiB);
    CHECK(allocations.Allocations() == 2); // each re-specification counts
    const unsigned two = 2;
    allocations.Delete(Object::Buffer, 1, &two);
    CHECK(allocations.Live() == 0);

    // The total limit counts the bytes the re-specification replaces: 3 + 12 = 15 MiB live, not above 15
    allocations.SetFailAllocTotalAbove(15 * kMiB);
    CHECK(allocations.Allocate("glBufferData", Object::Buffer, 3, 3 * kMiB, 0, 0, false).empty());
    CHECK(allocations.Allocate("glBufferData", Object::Buffer, 4, 10 * kMiB, 0, 0, false).empty());
    CHECK(allocations.Allocate("glBufferData", Object::Buffer, 4, 12 * kMiB, 0, 0, false).empty());
    CHECK(allocations.Live() == 15 * kMiB);
    CHECK(allocations.Allocate("glTexStorage3D", Object::Texture, 4, 1 * kMiB, 64, 64, false) ==
          "vkhost: opengl: glTexStorage3D of 1 MiB refused at 15 MiB live (--fail-alloc-total-above)");
    CHECK(allocations.Live() == 15 * kMiB);
    CHECK(allocations.Failed() == 1);
}

TEST_CASE("GL allocations: a refused re-specification keeps the object's bytes", "[vkhost]") {
    GlAllocations allocations;
    allocations.SetFailAllocAbove(64 * kMiB);
    CHECK(allocations.Allocate("glBufferData", Object::Buffer, 5, 40 * kMiB, 0, 0, false).empty());
    CHECK(allocations.Allocate("glBufferData", Object::Buffer, 5, 132 * kMiB, 0, 0, false) ==
          "vkhost: opengl: glBufferData of 132 MiB refused (--fail-alloc-above)");
    CHECK(allocations.Live() == 40 * kMiB);
    CHECK(allocations.Peak() == 40 * kMiB);
    CHECK(allocations.Allocations() == 1);
    CHECK(allocations.Failed() == 1);
    // The core's next glGetError answers GL_OUT_OF_MEMORY once
    CHECK(allocations.TakeInjectedOutOfMemory());
    CHECK_FALSE(allocations.TakeInjectedOutOfMemory());
    // ... and the delete takes the old store's bytes
    const unsigned five = 5;
    allocations.Delete(Object::Buffer, 1, &five);
    CHECK(allocations.Live() == 0);
}

TEST_CASE("GL allocations: deletes of names never allocated change nothing", "[vkhost]") {
    GlAllocations allocations;
    CHECK(allocations.Allocate("glBufferData", Object::Buffer, 7, 2 * kMiB, 0, 0, false).empty());
    const unsigned names[] = {0, 8, 9};
    allocations.Delete(Object::Buffer, 3, names);
    const unsigned seven = 7;
    allocations.Delete(Object::Texture, 1, &seven); // a texture 7 was never allocated
    allocations.Delete(Object::Buffer, 1, nullptr);
    allocations.Delete(Object::Buffer, 0, &seven);
    CHECK(allocations.Live() == 2 * kMiB);
    allocations.Delete(Object::Buffer, 1, &seven);
    allocations.Delete(Object::Buffer, 1, &seven); // deleted twice
    CHECK(allocations.Live() == 0);
}

TEST_CASE("GL allocations: the output texture limit applies to glTexImage2D only", "[vkhost]") {
    GlAllocations allocations;
    allocations.SetFailOutputImagesAbove(2);
    CHECK(allocations.Allocate("glTexImage2D", Object::Texture, 1, uint64_t{4} * 704 * 448, 704, 448, true).empty());
    CHECK(allocations.Allocate("glTexImage2D", Object::Texture, 1, uint64_t{4} * 960 * 672, 960, 672, true) ==
          "vkhost: opengl: glTexImage2D of a 960x672 texture refused (--fail-output-images-above)");
    CHECK(allocations.Live() == uint64_t{4} * 704 * 448);
    // Not the output texture (the flag the wrapper passes for glTexImage2D only): made
    CHECK(allocations.Allocate("glTexStorage2D", Object::Texture, 2, uint64_t{4} * 960 * 672, 960, 672, false).empty());
    CHECK(allocations.Failed() == 1);

    // A runs window without a limit refuses every output texture inside it
    GlAllocations windowed;
    windowed.SetFailOutputImagesRuns(100, 160);
    windowed.ArmOutputImagesFailure(99);
    CHECK(windowed.Allocate("glTexImage2D", Object::Texture, 1, 4 * 320 * 224, 320, 224, true).empty());
    windowed.ArmOutputImagesFailure(100);
    CHECK_FALSE(windowed.Allocate("glTexImage2D", Object::Texture, 1, 4 * 224 * 320, 224, 320, true).empty());
    windowed.ArmOutputImagesFailure(160);
    CHECK(windowed.Allocate("glTexImage2D", Object::Texture, 1, 4 * 224 * 320, 224, 320, true).empty());
}

TEST_CASE("GL allocations: --fail-alloc-runs arms the size limit per run", "[vkhost]") {
    GlAllocations allocations;
    allocations.SetFailAllocAbove(30 * kMiB);
    allocations.SetFailAllocRuns(150, 152);
    allocations.ArmAllocFailure(149);
    CHECK(allocations.Allocate("glTexStorage3D", Object::Texture, 1, 132 * kMiB, 1408, 1024, false).empty());
    allocations.ArmAllocFailure(150);
    CHECK_FALSE(allocations.Allocate("glTexStorage3D", Object::Texture, 2, 33 * kMiB, 704, 512, false).empty());
    CHECK(allocations.Allocate("glTexStorage3D", Object::Texture, 2, 8 * kMiB, 704, 512, false).empty());
    allocations.ArmAllocFailure(152);
    CHECK(allocations.Allocate("glTexStorage3D", Object::Texture, 3, 33 * kMiB, 704, 512, false).empty());
    CHECK(allocations.Failed() == 1);
}

TEST_CASE("GL allocations: a context gone forgets its objects and flag, not the run's counts", "[vkhost]") {
    GlAllocations allocations;
    allocations.SetFailAllocAbove(8 * kMiB);
    CHECK(allocations.Allocate("glBufferData", Object::Buffer, 1, 6 * kMiB, 0, 0, false).empty());
    CHECK_FALSE(allocations.Allocate("glBufferData", Object::Buffer, 2, 9 * kMiB, 0, 0, false).empty());
    allocations.ForgetContext();
    CHECK(allocations.Live() == 0);
    CHECK_FALSE(allocations.TakeInjectedOutOfMemory());
    CHECK(allocations.Peak() == 6 * kMiB);
    CHECK(allocations.Allocations() == 1);
    CHECK(allocations.Failed() == 1);
    // A new context's object 1 is a new object
    CHECK(allocations.Allocate("glBufferData", Object::Buffer, 1, 2 * kMiB, 0, 0, false).empty());
    CHECK(allocations.Live() == 2 * kMiB);
}
