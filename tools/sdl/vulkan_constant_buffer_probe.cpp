#include <SDL3/SDL.h>

#include <cstdio>

namespace {

constexpr int kSkipped = 77;
constexpr int kDraws = 3000;
constexpr int kTargetWidth = 640;
constexpr int kTargetHeight = 480;
constexpr int kQuad = 8;

struct Pixel {
  Uint8 r = 0;
  Uint8 g = 0;
  Uint8 b = 0;
};

SDL_FRect QuadAt(int draw) {
  return SDL_FRect{static_cast<float>((draw % 75) * kQuad), static_cast<float>((draw / 75) * kQuad),
                   static_cast<float>(kQuad), static_cast<float>(kQuad)};
}

Pixel ReadPixel(SDL_Surface* surface, const SDL_FRect& quad) {
  Pixel pixel;
  (void)SDL_ReadSurfacePixel(surface, static_cast<int>(quad.x) + kQuad / 2, static_cast<int>(quad.y) + kQuad / 2,
                             &pixel.r, &pixel.g, &pixel.b, nullptr);
  return pixel;
}

}

extern "C" int __lsan_is_turned_off() { return 1; }

int main() {
  if (!SDL_Init(SDL_INIT_VIDEO)) {
    std::printf("skipped: no video: %s\n", SDL_GetError());
    return kSkipped;
  }
  SDL_Window* window = SDL_CreateWindow("vulkan constant buffer probe", kTargetWidth, kTargetHeight, SDL_WINDOW_HIDDEN);
  SDL_Renderer* renderer = window == nullptr ? nullptr : SDL_CreateRenderer(window, "vulkan");
  if (renderer == nullptr) {
    std::printf("skipped: no vulkan renderer: %s\n", SDL_GetError());
    SDL_Quit();
    return kSkipped;
  }
  SDL_Texture* white = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGBA8888, SDL_TEXTUREACCESS_STATIC, kQuad, kQuad);
  SDL_Texture* target =
      SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGBA8888, SDL_TEXTUREACCESS_TARGET, kTargetWidth, kTargetHeight);
  Uint32 texels[kQuad * kQuad];
  for (Uint32& texel : texels) {
    texel = 0xffffffffU;
  }
  if (white == nullptr || target == nullptr || !SDL_UpdateTexture(white, nullptr, texels, kQuad * 4) ||
      !SDL_SetRenderTarget(renderer, target)) {
    std::printf("setup failed: %s\n", SDL_GetError());
    return 1;
  }
  (void)SDL_SetRenderDrawColor(renderer, 0, 0, 0, 255);
  (void)SDL_RenderClear(renderer);
  for (int draw = 0; draw < kDraws; ++draw) {
    const SDL_FRect quad = QuadAt(draw);
    const Uint8 shade = static_cast<Uint8>(16 + draw % 200);
    if (draw % 2 == 1) {
      (void)SDL_SetTextureColorMod(white, shade, 255 - shade, 128);
      (void)SDL_RenderTexture(renderer, white, nullptr, &quad);
    } else {
      (void)SDL_SetRenderDrawColor(renderer, 255 - shade, shade, 64, 255);
      (void)SDL_RenderFillRect(renderer, &quad);
    }
  }
  SDL_Surface* pixels = SDL_RenderReadPixels(renderer, nullptr);
  if (pixels == nullptr) {
    std::printf("read back failed: %s\n", SDL_GetError());
    return 1;
  }
  int wrong = 0;
  for (int draw = 0; draw < kDraws; ++draw) {
    const Uint8 shade = static_cast<Uint8>(16 + draw % 200);
    const Pixel expected = draw % 2 == 1 ? Pixel{shade, static_cast<Uint8>(255 - shade), 128}
                                         : Pixel{static_cast<Uint8>(255 - shade), shade, 64};
    const Pixel seen = ReadPixel(pixels, QuadAt(draw));
    if (seen.r != expected.r || seen.g != expected.g || seen.b != expected.b) {
      if (wrong++ < 5) {
        std::printf("draw %d: expected %d,%d,%d, saw %d,%d,%d\n", draw, expected.r, expected.g, expected.b, seen.r,
                    seen.g, seen.b);
      }
    }
  }
  std::printf("%s renderer, %d draws, %d drawn wrong\n", SDL_GetRendererName(renderer), kDraws, wrong);
  SDL_DestroySurface(pixels);
  SDL_DestroyRenderer(renderer);
  SDL_DestroyWindow(window);
  SDL_Quit();
  return wrong == 0 ? 0 : 1;
}
