// brimir_vkhost's count of hidden frames (video disabled) in which the core made no GPU call
// (tools/vkhost/provider_common.hpp HiddenFrameWork, the OpenGL summary's "hidden frames without GL work").
#include "catch_amalgamated.hpp"

#include "../../tools/vkhost/provider_common.hpp"

using vkhost::HiddenFrameWork;

TEST_CASE("Hidden frames without GPU work: only hidden runs with no call count", "[vkhost]") {
    HiddenFrameWork work;
    CHECK(work.WithoutWork() == 0);

    // A hidden run with calls, a hidden run without, a shown run without
    work.BeginRun(false, 10);
    work.EndRun(15);
    CHECK(work.WithoutWork() == 0);
    work.BeginRun(false, 15);
    work.EndRun(15);
    CHECK(work.WithoutWork() == 1);
    work.BeginRun(true, 15);
    work.EndRun(15);
    CHECK(work.WithoutWork() == 1);

    // An EndRun without its BeginRun (or a second one) counts nothing
    work.EndRun(15);
    CHECK(work.WithoutWork() == 1);
    work.BeginRun(false, 15);
    work.EndRun(15);
    work.EndRun(15);
    CHECK(work.WithoutWork() == 2);
}
