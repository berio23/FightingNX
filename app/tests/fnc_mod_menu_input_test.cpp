// app/tests/fnc_mod_menu_input_test.cpp
//   clang++ -O2 -std=c++20 -Iapp/src app/tests/fnc_mod_menu_input_test.cpp -o out/tools/fnc_mod_menu_input_test.exe
#include <cstdio>
#include <cstdlib>
#include "fnc/fnc_mod_menu_input.h"
using namespace fnc_menu;
static int g_fail = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); ++g_fail; } } while (0)
int main() {
  constexpr uint16_t BACK = InputGate::kBack, A = InputGate::kA, B = InputGate::kB, UP = InputGate::kUp,
                     DOWN = InputGate::kDown;
  {  // a short Back press passes to the game, nothing opens
    InputGate g;
    Step s = g.Update(BACK, 0);
    CHECK(!s.open && !s.neutral);
    s = g.Update(BACK, 1000);
    CHECK(!s.open && !s.neutral);
    s = g.Update(0, 1100);
    CHECK(!s.open && !s.neutral);
  }
  {  // 3 s held opens; the pad is neutral from then on
    InputGate g;
    g.Update(BACK, 0);
    Step s = g.Update(BACK, 2999);
    CHECK(!s.open);
    s = g.Update(BACK, 3000);
    CHECK(s.open && s.just_opened && s.neutral);
    s = g.Update(BACK, 3100);  // still held: neither opens again nor closes
    CHECK(s.open && !s.just_opened && s.neutral && s.action == Action::None);
  }
  {  // navigation acts on press edges only
    InputGate g;
    g.Update(BACK, 0);
    g.Update(BACK, 3000);
    g.Update(0, 3100);
    Step s = g.Update(DOWN, 3200);
    CHECK(s.action == Action::Down);
    s = g.Update(DOWN, 3300);
    CHECK(s.action == Action::None);
    s = g.Update(0, 3400);
    s = g.Update(UP, 3500);
    CHECK(s.action == Action::Up);
    g.Update(0, 3600);
    s = g.Update(A, 3700);
    CHECK(s.action == Action::Activate && s.neutral);
  }
  {  // B closes; the game stays neutral until every button is up
    InputGate g;
    g.Update(BACK, 0);
    g.Update(BACK, 3000);
    g.Update(0, 3100);
    Step s = g.Update(B, 3200);
    CHECK(s.action == Action::Close && !s.open && s.neutral);
    s = g.Update(B, 3300);
    CHECK(!s.open && s.neutral);
    s = g.Update(0, 3400);
    CHECK(!s.open && !s.neutral);
  }
  {  // Back closes only after it was released once
    InputGate g;
    g.Update(BACK, 0);
    g.Update(BACK, 3000);
    g.Update(0, 3100);
    Step s = g.Update(BACK, 3200);
    CHECK(s.action == Action::Close && !s.open);
    s = g.Update(BACK, 7000);  // held again right away: does not reopen without a fresh 3 s from a release
    CHECK(!s.open);
    g.Update(0, 7100);
    g.Update(BACK, 7200);
    s = g.Update(BACK, 10200);
    CHECK(s.open && s.just_opened);
  }
  {  // Close() from the menu's Close line
    InputGate g;
    g.Update(BACK, 0);
    g.Update(BACK, 3000);
    g.Update(0, 3100);
    g.Update(A, 3200);
    g.Close();
    Step s = g.Update(A, 3300);  // A still down: neutral until released
    CHECK(!s.open && s.neutral);
    s = g.Update(0, 3400);
    CHECK(!s.neutral);
  }
  {  // D-pad left / right act on their press edges
    InputGate g;
    g.Update(BACK, 0);
    g.Update(BACK, 3000);
    g.Update(0, 3100);
    CHECK(g.Update(InputGate::kLeft, 3200).action == Action::Left);
    CHECK(g.Update(InputGate::kLeft, 3300).action == Action::None);  // held: once
    g.Update(0, 3400);
    CHECK(g.Update(InputGate::kRight, 3500).action == Action::Right);
  }
  {  // with B as "back" (the guide), B steps back without closing; Back ("-") still closes
    InputGate g;
    g.Update(BACK, 0);
    g.Update(BACK, 3000);
    g.Update(0, 3100);
    g.set_b_is_back(true);
    Step s = g.Update(B, 3200);
    CHECK(s.open && s.action == Action::Back && g.open());
    g.Update(0, 3300);
    s = g.Update(BACK, 3400);
    CHECK(!s.open && s.action == Action::Close && !g.open());
  }
  {  // closing resets B to close next time
    InputGate g;
    g.set_b_is_back(true);
    g.Update(BACK, 0);
    g.Update(BACK, 3000);
    g.Update(0, 3100);
    g.Close();
    g.Update(0, 3200);
    g.Update(BACK, 4000);
    g.Update(BACK, 7000);
    g.Update(0, 7100);
    Step s = g.Update(B, 7200);
    CHECK(!s.open && s.action == Action::Close);
  }
  std::printf(g_fail ? "%d failure(s)\n" : "all passed\n", g_fail);
  return g_fail ? 1 : 0;
}
