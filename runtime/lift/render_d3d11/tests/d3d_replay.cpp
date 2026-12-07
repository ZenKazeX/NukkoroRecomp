// Replays a recorded packet stream (render/packet_stream.h, recorded from the D3D12 renderer of a non-shipping game
// with GEKKO_PACKET_RECORD=<file>) through BOTH Direct3D backends of the render facade at once, in the recorded order
// (the history-only frames too), and compares every capture pixel by pixel (docs/visibility-layer/W5_NOTES.md 6).
// With --isolate, chosen captures are also rendered draw by draw: for every draw of the packet, the packet with only
// that draw (every other pass empty, histories not committed) on both APIs - the draws whose solo pictures differ are
// listed with their recipe and material, then summed by that signature. Headless (no window).
//
//   shadow_d3d_replay <stream> --out <dir> [--samples N] [--isolate i,j,...] [--png]
//     --isolate: 1-based capture numbers to take apart draw by draw.  --png: write both captures and a diff picture.
//     --variants: each differing isolated draw again with one feature taken out at a time.
//     --prefix: the isolated captures also by growing prefix: draws [0, k) for every k, both APIs; each k where the
//       count of differing pixels changes is listed with the draw added, the differing pixels and whether each API
//       repeats its own picture (the differences that only appear when draws interact).
//     --repeat: every capture's packet twice more on each API (histories not committed): does an API repeat itself?
//     --time c:n,...: capture c's packet n times on each API (read back every time, histories not committed): the
//       mean and the median time of one render, per API.
//     --dump c:k,...: raw RGBA pictures (<out>/<name>-<api>.rgba, width x height x 4 bytes) of capture c: k = "all" the
//       whole capture as recorded, "sN" draw N alone, "pN" the draws [0, N). With SHADOW_R2_RESOLVE_LOW_BYTE=1..5 set
//       (non-shipping builds) the pictures hold the low byte of each 16-bit value: 1 the resolved mean, 2..5 sample
//       0..3 - so five runs give every sample of a pixel on both APIs.
//     --attr i,j,...: the stored samples of capture i (low bytes of the four 16-bit samples, read in this one process
//       through set_resolve_low_byte_override) on both APIs: how many pixels hold a differing sample, and of those how
//       many are flat (four equal samples) on one API only; then by growing prefix which draw first makes each of
//       those pixels differ, listed by draw with its recipe, and the worst draws again alone. Also writes
//       <out>/c<i>-s<n>-<api>.rgba (n = 0..3). --attr-brief: the counts and the dumps only (no prefixes).
//       --context c:d,...: (with --attr c) the draws [j, d] alone for j going back from d - the context draw d needs.
//       --attr-depth: the same of the stored depth samples (low 24 bits of each float; set_depth_bits_override).
//       --attr-sources: the same of the multisampled 8-bit glare-sources target instead of the scene (the renderers
//       are made with debug_glare_only and debug_glare_parts 1: every picture is the glare sources alone, and the
//       sources' resolve returns one stored sample - set_glare_source_sample_override).

#define _CRT_SECURE_NO_WARNINGS
#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "assets/texture_import.h"
#include "render/packet_stream.h"
#include "render/renderer.h"

#if defined(_MSC_VER)
#pragma warning(push, 0)
#endif
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "stb_image_write.h"
#if defined(_MSC_VER)
#pragma warning(pop)
#endif

using namespace shadow;

namespace {

using HandleMap = std::map<std::uint32_t, std::uint32_t>;

std::uint32_t mapped(const HandleMap& map, std::uint32_t recorded) {
    if (recorded == 0)
        return 0;
    const auto found = map.find(recorded);
    return found != map.end() ? found->second : 0u;
}

void remap(render::FramePacket& packet, const HandleMap& textures, const HandleMap& meshes) {
    for (render::DrawRecord& draw : packet.draws) {
        draw.mesh.value = mapped(meshes, draw.mesh.value);
        draw.material.texture.value = mapped(textures, draw.material.texture.value);
        draw.material.extra.texture.value = mapped(textures, draw.material.extra.texture.value);
    }
    for (render::ParticleBatch& batch : packet.particle_batches)
        batch.texture.value = mapped(textures, batch.texture.value);
    for (render::ImmediateDraw& im : packet.immediates)
        im.texture.value = mapped(textures, im.texture.value);
}

struct Backend {
    const char* name;
    render::Renderer renderer;
    HandleMap textures, meshes;
};

struct Diff {
    std::size_t any = 0, over1 = 0, over8 = 0;
    int largest = 0;
};

Diff compare(const std::vector<std::uint8_t>& a, const std::vector<std::uint8_t>& b, std::vector<std::uint8_t>* picture) {
    Diff d;
    if (picture)
        picture->assign(a.size(), 255);
    for (std::size_t p = 0; p + 3 < a.size() && p + 3 < b.size(); p += 4) {
        int m = 0;
        for (int k = 0; k < 3; ++k) {
            const int e = std::abs(static_cast<int>(a[p + k]) - static_cast<int>(b[p + k]));
            m = std::max(m, e);
            if (picture)
                (*picture)[p + k] = static_cast<std::uint8_t>(std::min(255, e * 32));
        }
        d.any += m > 0;
        d.over1 += m > 1;
        d.over8 += m > 8;
        d.largest = std::max(d.largest, m);
    }
    return d;
}

const char* pass_kind(render::PassKind k) {
    switch (k) {
    case render::PassKind::Scene: return "scene";
    case render::PassKind::GlareSources: return "glare-sources";
    case render::PassKind::Glare: return "glare";
    case render::PassKind::Snapshot: return "snapshot";
    case render::PassKind::SaveHistory: return "history";
    }
    return "?";
}

// The properties that choose a draw's shader path and fixed function: what the isolated draws are grouped by.
std::string signature(const render::FramePacket& p, std::uint32_t d, render::PassKind kind) {
    const render::DrawRecord& r = p.draws[d];
    std::ostringstream s;
    const bool particles = r.particles != render::kNoParticles, immediate = r.immediate != render::kNoImmediate;
    s << pass_kind(kind) << ' ' << (particles ? "particles" : immediate ? "immediate" : r.bones.count ? "skinned" : "static");
    s << " blend " << static_cast<int>(r.recipe.src) << '/' << static_cast<int>(r.recipe.dst) << " depth "
      << r.recipe.depth_test << r.recipe.depth_write << " cull " << static_cast<int>(r.recipe.cull) << " fog "
      << r.recipe.fog << ':' << static_cast<int>(r.recipe.fog_mode) << " cutoff " << (r.recipe.alpha_cutoff > 0.0f);
    if (!particles && !immediate) {
        const render::Material& m = r.material;
        s << " tex " << (m.texture.value != 0) << " filter " << static_cast<int>(m.sampler.filter) << " addr "
          << static_cast<int>(m.sampler.u) << static_cast<int>(m.sampler.v) << " P" << m.vertex_colours << " M"
          << m.modulate << " L" << m.lit << " X" << m.ambient << " combine " << static_cast<int>(m.combine) << " extra "
          << static_cast<int>(m.extra.kind) << " lights " << (r.lights != render::kNoLights) << " dissolve "
          << (m.dissolve > 0.0f) << " uvxf "
          << !(m.uv_transform[0][0] == 1 && m.uv_transform[0][1] == 0 && m.uv_transform[0][2] == 0 &&
               m.uv_transform[1][0] == 0 && m.uv_transform[1][1] == 1 && m.uv_transform[1][2] == 0);
    }
    return s.str();
}

// Up to `limit` differing pixels: place and both colours.
void list_pixels(const std::vector<std::uint8_t>& a, const std::vector<std::uint8_t>& b, std::uint32_t width,
                 int limit, const char* indent) {
    for (std::size_t q = 0; q + 3 < a.size() && q + 3 < b.size() && limit > 0; q += 4) {
        if (a[q] == b[q] && a[q + 1] == b[q + 1] && a[q + 2] == b[q + 2])
            continue;
        --limit;
        std::printf("%s(%zu, %zu): d3d12 %d,%d,%d d3d11 %d,%d,%d\n", indent, (q / 4) % width, (q / 4) / width, a[q],
                    a[q + 1], a[q + 2], b[q], b[q + 1], b[q + 2]);
    }
}

// A draw's own numbers (after the signature): what else could tell two draws of one signature apart.
void describe(const render::DrawRecord& r, const char* indent) {
    const render::Material& m = r.material;
    std::printf("%smesh %u submesh %u texture %u layer %d lights %u bones %u colour %.9g %.9g %.9g %.9g ka %.9g\n", indent,
                r.mesh.value, r.submesh, m.texture.value, static_cast<int>(r.layer), r.lights, r.bones.count,
                m.colour.x, m.colour.y, m.colour.z, m.colour.w, m.ka);
    std::printf("%suv rows %.9g %.9g %.9g | %.9g %.9g %.9g\n", indent, m.uv_transform[0][0], m.uv_transform[0][1],
                m.uv_transform[0][2], m.uv_transform[1][0], m.uv_transform[1][1], m.uv_transform[1][2]);
    for (int row = 0; row < 3; ++row)
        std::printf("%sworld %.9g %.9g %.9g %.9g\n", indent, r.world.m[row][0], r.world.m[row][1], r.world.m[row][2],
                    r.world.m[row][3]);
}

// One feature of a draw taken out (--variants; --prefix applies them to the draw a prefix step adds).
using Edit = void (*)(render::FramePacket&, render::DrawRecord&);
const std::pair<const char*, Edit> kEdits[] = {
    {"no fog", [](render::FramePacket&, render::DrawRecord& d) { d.recipe.fog = false; }},
    {"no texture", [](render::FramePacket& p, render::DrawRecord& d) {
         d.material.texture.value = 0;
         if (d.particles != render::kNoParticles && d.particles < p.particle_batches.size())
             p.particle_batches[d.particles].texture.value = 0;
     }},
    {"no modulate", [](render::FramePacket&, render::DrawRecord& d) { d.material.modulate = false; }},
    {"no vertex colours", [](render::FramePacket&, render::DrawRecord& d) { d.material.vertex_colours = false; }},
    {"no blend", [](render::FramePacket&, render::DrawRecord& d) {
         d.recipe.src = render::Blend::One;
         d.recipe.dst = render::Blend::Zero;
     }},
    {"no depth", [](render::FramePacket&, render::DrawRecord& d) {
         d.recipe.depth_test = false;
         d.recipe.depth_write = false;
     }},
    {"no cutoff", [](render::FramePacket&, render::DrawRecord& d) { d.recipe.alpha_cutoff = 0.0f; }},
    {"point filter", [](render::FramePacket& p, render::DrawRecord& d) {
         d.material.sampler.filter = render::Filter::Point;
         if (d.particles != render::kNoParticles && d.particles < p.particle_batches.size())
             p.particle_batches[d.particles].sampler.filter = render::Filter::Point;
     }},
    {"linear filter", [](render::FramePacket& p, render::DrawRecord& d) {
         d.material.sampler.filter = render::Filter::Linear;
         if (d.particles != render::kNoParticles && d.particles < p.particle_batches.size())
             p.particle_batches[d.particles].sampler.filter = render::Filter::Linear;
     }},
    {"identity uv", [](render::FramePacket&, render::DrawRecord& d) {
         const float identity[2][3] = {{1, 0, 0}, {0, 1, 0}};
         std::memcpy(d.material.uv_transform, identity, sizeof identity);
     }},
};

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "usage: shadow_d3d_replay <stream> --out <dir> [--samples N] [--isolate i,j] [--png]\n");
        return 2;
    }
    const std::string stream = argv[1];
    std::string out_dir = ".";
    std::set<int> isolate, attribute;
    std::vector<std::pair<int, std::string>> dumps;  // capture, "all" | "sN" | "pN"
    std::vector<std::pair<int, int>> timings;         // capture, renders
    std::vector<std::pair<int, int>> contexts;        // capture, draw
    bool png = false, variants = false, prefix = false, repeat = false, attr_brief = false, attr_sources = false, attr_depth = false;
    std::uint32_t samples = 4;
    for (int i = 2; i < argc; ++i) {
        if (std::strcmp(argv[i], "--out") == 0 && i + 1 < argc)
            out_dir = argv[++i];
        else if (std::strcmp(argv[i], "--samples") == 0 && i + 1 < argc)
            samples = static_cast<std::uint32_t>(std::atoi(argv[++i]));
        else if (std::strcmp(argv[i], "--png") == 0)
            png = true;
        else if (std::strcmp(argv[i], "--variants") == 0)
            variants = true;
        else if (std::strcmp(argv[i], "--prefix") == 0)
            prefix = true;
        else if (std::strcmp(argv[i], "--repeat") == 0)
            repeat = true;
        else if (std::strcmp(argv[i], "--attr-brief") == 0)
            attr_brief = true;
        else if (std::strcmp(argv[i], "--attr-sources") == 0)
            attr_sources = true;
        else if (std::strcmp(argv[i], "--attr-depth") == 0)
            attr_depth = true;
        else if (std::strcmp(argv[i], "--time") == 0 && i + 1 < argc) {
            std::stringstream list(argv[++i]);
            std::string item;
            while (std::getline(list, item, ',')) {
                const std::size_t colon = item.find(':');
                if (colon != std::string::npos)
                    timings.emplace_back(std::atoi(item.substr(0, colon).c_str()), std::atoi(item.substr(colon + 1).c_str()));
            }
        } else if (std::strcmp(argv[i], "--context") == 0 && i + 1 < argc) {
            std::stringstream list(argv[++i]);
            std::string item;
            while (std::getline(list, item, ',')) {
                const std::size_t colon = item.find(':');
                if (colon != std::string::npos)
                    contexts.emplace_back(std::atoi(item.substr(0, colon).c_str()), std::atoi(item.substr(colon + 1).c_str()));
            }
        } else if (std::strcmp(argv[i], "--dump") == 0 && i + 1 < argc) {
            std::stringstream list(argv[++i]);
            std::string item;
            while (std::getline(list, item, ',')) {
                const std::size_t colon = item.find(':');
                if (colon != std::string::npos)
                    dumps.emplace_back(std::atoi(item.substr(0, colon).c_str()), item.substr(colon + 1));
            }
        }
        else if (std::strcmp(argv[i], "--attr") == 0 && i + 1 < argc) {
            std::stringstream list(argv[++i]);
            std::string item;
            while (std::getline(list, item, ','))
                attribute.insert(std::atoi(item.c_str()));
        }
        else if (std::strcmp(argv[i], "--isolate") == 0 && i + 1 < argc) {
            std::stringstream list(argv[++i]);
            std::string item;
            while (std::getline(list, item, ','))
                isolate.insert(std::atoi(item.c_str()));
        }
    }
    std::filesystem::create_directories(out_dir);
    Backend backends[2] = {{"d3d12"}, {"d3d11"}};
    std::string error;
    for (int b = 0; b < 2; ++b) {
        render::RendererOptions options;
        options.api = b == 0 ? render::GraphicsApi::D3D12 : render::GraphicsApi::D3D11;
        options.msaa_samples = samples;
        if (attr_sources) {  // the picture is the glare sources alone (the composite replaces the scene)
            options.debug_glare_only = true;
            options.debug_glare_parts = 1;
        }
        if (!backends[b].renderer.create(options, &error)) {
            std::fprintf(stderr, "%s create: %s\n", backends[b].name, error.c_str());
            return 2;
        }
    }
    render::PacketReader reader;
    if (!reader.open(stream, &error)) {
        std::fprintf(stderr, "%s\n", error.c_str());
        return 2;
    }
    std::uint64_t events = 0, frames = 0, failures = 0;
    int captures = 0;
    Diff all;
    std::map<std::string, std::pair<std::size_t, Diff>> by_signature;  // isolated draws: count, summed differences
    render::StreamRecord r;
    while (reader.next(&r, &error)) {
        ++events;
        for (Backend& be : backends) {
            render::Renderer& R = be.renderer;
            switch (r.event) {
            case render::StreamEvent::TextureSource: {
                assets::TextureImage image;
                std::string why;
                render::TextureHandle made;
                if (assets::import_texture(r.record, r.options, &image, &why))
                    made = R.create_texture(r.scope, image, &why);
                failures += !made;
                be.textures[r.handle] = made.value;
                break;
            }
            case render::StreamEvent::TextureImage: {
                std::string why;
                const render::TextureHandle made = R.create_texture(r.scope, r.image, &why);
                failures += !made;
                be.textures[r.handle] = made.value;
                break;
            }
            case render::StreamEvent::Mesh: {
                std::string why;
                const render::MeshHandle made = R.create_mesh(r.scope, r.mesh, &why);
                failures += !made;
                be.meshes[r.handle] = made.value;
                break;
            }
            case render::StreamEvent::Release:
                if (r.texture)
                    R.release(render::TextureHandle{mapped(be.textures, r.handle)}, r.tick);
                else
                    R.release(render::MeshHandle{mapped(be.meshes, r.handle)}, r.tick);
                break;
            case render::StreamEvent::FinishPackets: R.finish_packets(r.tick); break;
            case render::StreamEvent::ReleaseScope: R.release_scope(r.scope); break;
            case render::StreamEvent::InvalidateHistories: R.invalidate_histories(); break;
            case render::StreamEvent::Frame: break;
            }
        }
        if (r.event != render::StreamEvent::Frame || r.width == 0 || r.height == 0)
            continue;
        ++frames;
        std::vector<std::uint8_t> rgba[2];
        render::FramePacket packets[2] = {r.packet, r.packet};
        for (int b = 0; b < 2; ++b) {
            remap(packets[b], backends[b].textures, backends[b].meshes);
            if (!backends[b].renderer.render_to_image(packets[b], r.width, r.height, r.read_back ? &rgba[b] : nullptr,
                                                      &error, r.commit_history)) {
                std::fprintf(stderr, "%s frame %llu: %s\n", backends[b].name, (unsigned long long)r.packet.tick,
                             error.c_str());
                return 3;
            }
        }
        if (!r.read_back)
            continue;
        ++captures;
        std::vector<std::uint8_t> picture;
        const Diff d = compare(rgba[0], rgba[1], png ? &picture : nullptr);
        all.any += d.any;
        all.over1 += d.over1;
        all.over8 += d.over8;
        all.largest = std::max(all.largest, d.largest);
        std::printf("capture %d frame %llu %ux%u: %zu draws; d3d12 vs d3d11 differing %zu, >1 %zu, >8 %zu, largest %d\n",
                    captures, (unsigned long long)r.packet.tick, r.width, r.height, r.packet.draws.size(), d.any,
                    d.over1, d.over8, d.largest);
        if (png) {
            for (int b = 0; b < 2; ++b) {
                const std::string path = out_dir + "/" + backends[b].name + "-" + std::to_string(captures) + ".png";
                stbi_write_png(path.c_str(), (int)r.width, (int)r.height, 4, rgba[b].data(), (int)r.width * 4);
            }
            const std::string path = out_dir + "/diff-" + std::to_string(captures) + ".png";
            stbi_write_png(path.c_str(), (int)r.width, (int)r.height, 4, picture.data(), (int)r.width * 4);
        }
        if (d.any != 0)
            list_pixels(rgba[0], rgba[1], r.width, 16, "  at ");
        for (const auto& [capture, renders] : timings) {
            if (capture != captures)
                continue;
            for (int b = 0; b < 2; ++b) {
                std::vector<double> ms;
                std::vector<std::uint8_t> timed;
                for (int n = 0; n < renders + 8; ++n) {
                    const auto t0 = std::chrono::steady_clock::now();
                    if (!backends[b].renderer.render_to_image(packets[b], r.width, r.height, &timed, &error, false)) {
                        std::fprintf(stderr, "%s time: %s\n", backends[b].name, error.c_str());
                        return 3;
                    }
                    if (n >= 8)  // the first renders warm caches
                        ms.push_back(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
                }
                std::sort(ms.begin(), ms.end());
                double sum = 0;
                for (const double v : ms)
                    sum += v;
                std::printf("  time capture %d %ux%u %s: %zu renders, mean %.3f ms, median %.3f ms, fastest %.3f ms\n", capture,
                            r.width, r.height, backends[b].name, ms.size(), ms.empty() ? 0.0 : sum / ms.size(),
                            ms.empty() ? 0.0 : ms[ms.size() / 2], ms.empty() ? 0.0 : ms.front());
            }
        }
        for (const auto& [capture, what] : dumps) {
            if (capture != captures)
                continue;
            std::vector<std::uint8_t> pictures[2];
            const std::uint32_t k = what.size() > 1 ? static_cast<std::uint32_t>(std::atoi(what.c_str() + 1)) : 0u;
            for (int b = 0; b < 2; ++b) {
                if (what == "all") {
                    pictures[b] = rgba[b];
                    continue;
                }
                render::FramePacket p = packets[b];
                for (render::PassRecord& pass : p.passes) {
                    if (what[0] == 'p')
                        pass.draw_count = pass.first_draw >= k ? 0u : std::min(pass.draw_count, k - pass.first_draw);
                    else if (k >= pass.first_draw && k < pass.first_draw + pass.draw_count) {
                        pass.first_draw = k;
                        pass.draw_count = 1;
                    } else
                        pass.draw_count = 0;
                }
                if (!backends[b].renderer.render_to_image(p, r.width, r.height, &pictures[b], &error, false)) {
                    std::fprintf(stderr, "%s dump %d:%s: %s\n", backends[b].name, capture, what.c_str(), error.c_str());
                    return 3;
                }
            }
            for (int b = 0; b < 2; ++b) {
                const std::string path = out_dir + "/c" + std::to_string(capture) + "-" + what + "-" + backends[b].name + ".rgba";
                if (FILE* f = std::fopen(path.c_str(), "wb")) {
                    std::fwrite(pictures[b].data(), 1, pictures[b].size(), f);
                    std::fclose(f);
                }
            }
            std::printf("  dump %d:%s %ux%u: d3d12 vs d3d11 differing %zu\n", capture, what.c_str(), r.width, r.height,
                        compare(pictures[0], pictures[1], nullptr).any);
        }
        if (repeat) {
            // The same packet twice more on each API, histories not committed: second against third render.
            std::vector<std::uint8_t> again[2][2];
            for (int n = 0; n < 2; ++n)
                for (int b = 0; b < 2; ++b)
                    if (!backends[b].renderer.render_to_image(packets[b], r.width, r.height, &again[b][n], &error, false)) {
                        std::fprintf(stderr, "%s repeat: %s\n", backends[b].name, error.c_str());
                        return 3;
                    }
            std::printf("  repeat: d3d12 against itself %zu, d3d11 against itself %zu, d3d12 vs d3d11 %zu and %zu\n",
                        compare(again[0][0], again[0][1], nullptr).any, compare(again[1][0], again[1][1], nullptr).any,
                        compare(again[0][0], again[1][0], nullptr).any, compare(again[0][1], again[1][1], nullptr).any);
        }
        for (bool once = attribute.count(captures) != 0; once; once = false) {
            // The four stored samples (low bytes) of a packet on one API.
            using Quad = std::array<std::vector<std::uint8_t>, 4>;
            const auto render4 = [&](int b, const render::FramePacket& p, Quad* out) {
                bool ok = true;
                for (int n = 0; n < 4 && ok; ++n) {
                    if (attr_depth)
                        render::set_depth_bits_override(1 + n);
                    else if (attr_sources)
                        render::set_glare_source_sample_override(1 + n);
                    else
                        render::set_resolve_low_byte_override(2 + n);
                    ok = backends[b].renderer.render_to_image(p, r.width, r.height, &(*out)[n], &error, false);
                }
                render::set_resolve_low_byte_override(-1);
                render::set_glare_source_sample_override(0);
                render::set_depth_bits_override(0);
                if (!ok)
                    std::fprintf(stderr, "%s attr: %s\n", backends[b].name, error.c_str());
                return ok;
            };
            const auto flat = [](const Quad& s, std::size_t q) {
                for (int n = 1; n < 4; ++n)
                    if (s[n][q] != s[0][q] || s[n][q + 1] != s[0][q + 1] || s[n][q + 2] != s[0][q + 2])
                        return false;
                return true;
            };
            const auto differs = [](const Quad& a, const Quad& b, std::size_t q) {
                for (int n = 0; n < 4; ++n)
                    if (a[n][q] != b[n][q] || a[n][q + 1] != b[n][q + 1] || a[n][q + 2] != b[n][q + 2])
                        return true;
                return false;
            };
            struct Classes {
                std::size_t differing = 0, flat12 = 0, flat11 = 0, both_flat = 0, neither = 0;
            };
            const auto classify = [&](const Quad& a, const Quad& b) {
                Classes c;
                for (std::size_t q = 0; q + 3 < a[0].size(); q += 4) {
                    if (!differs(a, b, q))
                        continue;
                    ++c.differing;
                    const bool fa = flat(a, q), fb = flat(b, q);
                    ++(fa && fb ? c.both_flat : fa ? c.flat12 : fb ? c.flat11 : c.neither);
                }
                return c;
            };
            const auto clip_prefix = [](render::FramePacket p, std::uint32_t k) {
                for (render::PassRecord& pass : p.passes)
                    pass.draw_count = pass.first_draw >= k ? 0u : std::min(pass.draw_count, k - pass.first_draw);
                return p;
            };
            const auto only = [](render::FramePacket p, std::uint32_t k) {
                for (render::PassRecord& pass : p.passes) {
                    if (k >= pass.first_draw && k < pass.first_draw + pass.draw_count) {
                        pass.first_draw = k;
                        pass.draw_count = 1;
                    } else {
                        pass.draw_count = 0;
                    }
                }
                return p;
            };
            const auto kind_of = [&](std::uint32_t index) {
                for (const render::PassRecord& pass : r.packet.passes)
                    if (index >= pass.first_draw && index < pass.first_draw + pass.draw_count)
                        return pass.kind;
                return render::PassKind::Scene;
            };
            const auto print_pixels = [&](const Quad& a, const Quad& b, int limit, const char* indent,
                                          const std::vector<std::uint32_t>* onset, std::uint32_t want) {
                for (std::size_t q = 0; q + 3 < a[0].size() && limit > 0; q += 4) {
                    if (!differs(a, b, q) || (onset != nullptr && (*onset)[q / 4] != want))
                        continue;
                    --limit;
                    std::printf("%s(%zu, %zu):", indent, (q / 4) % r.width, (q / 4) / r.width);
                    for (int api = 0; api < 2; ++api) {
                        const Quad& s = api == 0 ? a : b;
                        std::printf(" %s", api == 0 ? "d3d12" : "| d3d11");
                        for (int n = 0; n < 4; ++n)
                            std::printf(" %d,%d,%d", s[n][q], s[n][q + 1], s[n][q + 2]);
                    }
                    std::printf("\n");
                }
            };
            Quad full[2];
            if (!render4(0, packets[0], &full[0]) || !render4(1, packets[1], &full[1]))
                return 3;
            for (int b = 0; b < 2; ++b)
                for (int n = 0; n < 4; ++n) {
                    const std::string path = out_dir + "/c" + std::to_string(captures) + "-s" + std::to_string(n) + "-" +
                                             backends[b].name + ".rgba";
                    if (FILE* f = std::fopen(path.c_str(), "wb")) {
                        std::fwrite(full[b][n].data(), 1, full[b][n].size(), f);
                        std::fclose(f);
                    }
                }
            const Classes whole = classify(full[0], full[1]);
            std::printf("  attr capture %d: pixels with a differing sample %zu: flat on d3d12 only %zu, flat on d3d11 only %zu, "
                        "flat on both %zu, on neither %zu\n",
                        captures, whole.differing, whole.flat12, whole.flat11, whole.both_flat, whole.neither);
            {
                Quad again[2];
                if (!render4(0, packets[0], &again[0]) || !render4(1, packets[1], &again[1]))
                    return 3;
                const Classes c12 = classify(full[0], again[0]), c11 = classify(full[1], again[1]);
                std::printf("  attr capture %d rendered again: d3d12 against itself %zu, d3d11 against itself %zu\n", captures,
                            c12.differing, c11.differing);
            }
            // --context c:d: which earlier draws draw d needs for its differences - the draws [j, d] only, j going back
            // from d; then d with single earlier draws of the window that first differs.
            for (const auto& [capture, target] : contexts) {
                if (capture != captures || target < 0 || static_cast<std::size_t>(target) >= r.packet.draws.size())
                    continue;
                const std::uint32_t d = static_cast<std::uint32_t>(target);
                const auto window = [](render::FramePacket p, std::uint32_t from, std::uint32_t to, std::uint32_t also) {
                    // draws [from, to] and draw `also` (none: ~0u)
                    std::vector<render::PassRecord> passes;
                    for (const render::PassRecord& pass : p.passes) {
                        const std::uint32_t begin = pass.first_draw, end = pass.first_draw + pass.draw_count;
                        render::PassRecord q = pass;
                        if (also >= begin && also < end && !(also >= from && also <= to)) {
                            q.first_draw = also;
                            q.draw_count = 1;
                            passes.push_back(q);
                            q = pass;
                        }
                        const std::uint32_t a = std::max(begin, from), b = std::min(end, to + 1u);
                        q.first_draw = a < b ? a : begin;
                        q.draw_count = a < b ? b - a : 0u;
                        passes.push_back(q);
                    }
                    p.passes = passes;
                    return p;
                };
                const auto measure = [&](std::uint32_t from, std::uint32_t also, Classes* out) {
                    Quad s[2];
                    if (!render4(0, window(packets[0], from, d, also), &s[0]) ||
                        !render4(1, window(packets[1], from, d, also), &s[1]))
                        return false;
                    *out = classify(s[0], s[1]);
                    return true;
                };
                std::printf("  context capture %d draw %u | %s\n", captures, d, signature(r.packet, d, kind_of(d)).c_str());
                // How far back: every step to 24 draws, then growing by a quarter, the whole prefix last.
                std::vector<std::uint32_t> backs;
                for (std::uint32_t back = 0; back < d; back = back < 24u ? back + 1u : back + back / 4u)
                    backs.push_back(back);
                backs.push_back(d);
                std::uint32_t first_from = d;
                bool found = false;
                for (const std::uint32_t back : backs) {
                    Classes c;
                    if (!measure(d - back, ~0u, &c))
                        return 3;
                    if (back < 24u || back == d || c.differing != 0u)
                        std::printf("    draws [%u, %u]: differing %zu (flat d3d12 only %zu, d3d11 only %zu) | first: %s\n", d - back,
                                    d, c.differing, c.flat12, c.flat11,
                                    signature(r.packet, d - back, kind_of(d - back)).c_str());
                    if (c.differing != 0u && !found) {
                        found = true;
                        first_from = d - back;
                    }
                }
                if (found && first_from < d) {
                    for (std::uint32_t k = first_from; k < d && k < first_from + 48u; ++k) {
                        Classes c;
                        if (!measure(d, k, &c))
                            return 3;
                        if (c.differing != 0u)
                            std::printf("    draw %u with draw %u only: differing %zu (flat d3d12 only %zu, d3d11 only %zu) | %s\n", d,
                                        k, c.differing, c.flat12, c.flat11, signature(r.packet, k, kind_of(k)).c_str());
                    }
                }
            }
            if (attr_brief)
                break;
            // By growing prefix: the prefix at which each pixel starts to differ (and stays so to the end).
            const std::uint32_t count = static_cast<std::uint32_t>(r.packet.draws.size());
            std::vector<std::uint32_t> onset(full[0][0].size() / 4, 0u);  // 0: equal so far; k: differs since prefix k
            Quad last[2];
            for (std::uint32_t k = 0; k <= count; ++k) {
                if (!render4(0, clip_prefix(packets[0], k), &last[0]) || !render4(1, clip_prefix(packets[1], k), &last[1]))
                    return 3;
                for (std::size_t q = 0; q + 3 < last[0][0].size(); q += 4) {
                    if (!differs(last[0], last[1], q))
                        onset[q / 4] = 0u;
                    else if (onset[q / 4] == 0u)
                        onset[q / 4] = k + 1u;  // prefix k (k draws) is the first to differ
                }
            }
            const Classes end = classify(last[0], last[1]);
            std::printf("  attr capture %d, all %u draws as a prefix: differing %zu: flat on d3d12 only %zu, on d3d11 only %zu, "
                        "both %zu, neither %zu\n",
                        captures, count, end.differing, end.flat12, end.flat11, end.both_flat, end.neither);
            struct Tally {
                std::size_t flat12 = 0, flat11 = 0, both = 0, neither = 0;
                std::size_t all() const { return flat12 + flat11 + both + neither; }
            };
            std::map<std::uint32_t, Tally> by_prefix;
            for (std::size_t q = 0; q + 3 < last[0][0].size(); q += 4) {
                if (onset[q / 4] == 0u)
                    continue;
                Tally& t = by_prefix[onset[q / 4] - 1u];
                const bool fa = flat(last[0], q), fb = flat(last[1], q);
                ++(fa && fb ? t.both : fa ? t.flat12 : fb ? t.flat11 : t.neither);
            }
            std::vector<std::pair<std::uint32_t, Tally>> rows(by_prefix.begin(), by_prefix.end());
            std::sort(rows.begin(), rows.end(), [](const auto& a, const auto& b) { return a.second.all() > b.second.all(); });
            std::map<std::string, Tally> by_sig;
            for (const auto& [k, t] : rows) {
                const std::string sig = k == 0u ? std::string("(no draw)") : signature(r.packet, k - 1u, kind_of(k - 1u));
                Tally& s = by_sig[sig];
                s.flat12 += t.flat12;
                s.flat11 += t.flat11;
                s.both += t.both;
                s.neither += t.neither;
            }
            std::printf("  attr capture %d: %zu draws start differences; by recipe (pixels: flat d3d12 only, flat d3d11 only, "
                        "both, neither):\n", captures, rows.size());
            for (const auto& [sig, t] : by_sig)
                std::printf("    %6zu %6zu %6zu %6zu  %s\n", t.flat12, t.flat11, t.both, t.neither, sig.c_str());
            int listed = 0;
            for (const auto& [k, t] : rows) {
                if (++listed > 40)
                    break;
                if (k == 0u) {
                    std::printf("  attr no draw: %zu pixels\n", t.all());
                    continue;
                }
                const std::uint32_t di = k - 1u;
                const render::DrawRecord& draw = r.packet.draws[di];
                std::printf("  attr draw %u: flat d3d12 only %zu, flat d3d11 only %zu, both %zu, neither %zu | %s\n", di,
                            t.flat12, t.flat11, t.both, t.neither, signature(r.packet, di, kind_of(di)).c_str());
                if (draw.particles != render::kNoParticles && draw.particles < r.packet.particle_batches.size())
                    std::printf("      particles: %u\n", r.packet.particle_batches[draw.particles].count);
                else if (draw.immediate != render::kNoImmediate && draw.immediate < r.packet.immediates.size()) {
                    const render::ImmediateDraw& im = r.packet.immediates[draw.immediate];
                    std::printf("      immediate: topology %d space %d source %d vertices %u indices %u texture %u\n",
                                static_cast<int>(im.topology), static_cast<int>(im.space), static_cast<int>(im.source),
                                im.vertex_count, im.index_count, im.texture.value);
                } else
                    describe(draw, "      ");
                print_pixels(last[0], last[1], 4, "      ", &onset, k + 1u);
                if (listed > 12)
                    continue;
                // The same draw alone, and the prefix that ends with it rendered again.
                Quad solo[2], upto[2];
                if (!render4(0, only(packets[0], di), &solo[0]) || !render4(1, only(packets[1], di), &solo[1]) ||
                    !render4(0, clip_prefix(packets[0], k), &upto[0]) || !render4(1, clip_prefix(packets[1], k), &upto[1]))
                    return 3;
                const Classes s = classify(solo[0], solo[1]), p = classify(upto[0], upto[1]);
                std::printf("      alone: differing %zu (flat d3d12 only %zu, d3d11 only %zu, both %zu, neither %zu); "
                            "prefix %u: differing %zu (flat d3d12 only %zu, d3d11 only %zu, both %zu, neither %zu)\n",
                            s.differing, s.flat12, s.flat11, s.both_flat, s.neither, k, p.differing, p.flat12, p.flat11,
                            p.both_flat, p.neither);
                print_pixels(solo[0], solo[1], 3, "      alone ", nullptr, 0u);
            }
        }
        if (!isolate.count(captures))
            continue;
        // Draw by draw: the packet with only draw `k` (its pass keeps it, every other pass is empty).
        std::size_t differing = 0, varied = 0;
        bool failed = false;
        // Draw `k` alone on both APIs, after `edit` changed it (a variant), compared; `at`: the largest pixel.
        auto solo = [&](std::uint32_t k, render::PassKind* kind_out, auto&& edit, int* at) {
            std::vector<std::uint8_t> pictures[2];
            for (int b = 0; b < 2; ++b) {
                render::FramePacket p = packets[b];
                for (render::PassRecord& pass : p.passes) {
                    if (k >= pass.first_draw && k < pass.first_draw + pass.draw_count) {
                        if (kind_out)
                            *kind_out = pass.kind;
                        pass.first_draw = k;
                        pass.draw_count = 1;
                    } else {
                        pass.draw_count = 0;
                    }
                }
                edit(p, p.draws[k]);
                if (!backends[b].renderer.render_to_image(p, r.width, r.height, &pictures[b], &error, false)) {
                    std::fprintf(stderr, "%s isolated draw %u: %s\n", backends[b].name, k, error.c_str());
                    failed = true;
                    return Diff{};
                }
            }
            const Diff d = compare(pictures[0], pictures[1], nullptr);
            if (at) {  // the largest difference: its place and both colours
                int best = -1;
                std::size_t where = 0;
                for (std::size_t q = 0; q + 3 < pictures[0].size(); q += 4) {
                    int m = 0;
                    for (int c = 0; c < 3; ++c)
                        m = std::max(m, std::abs((int)pictures[0][q + c] - (int)pictures[1][q + c]));
                    if (m > best) {
                        best = m;
                        where = q;
                    }
                }
                *at = static_cast<int>(where / 4);
                std::printf("      largest at (%d, %d): d3d12 %d,%d,%d,%d d3d11 %d,%d,%d,%d\n", *at % (int)r.width,
                            *at / (int)r.width, pictures[0][where], pictures[0][where + 1], pictures[0][where + 2],
                            pictures[0][where + 3], pictures[1][where], pictures[1][where + 1],
                            pictures[1][where + 2], pictures[1][where + 3]);
            }
            return d;
        };
        const auto none = [](render::FramePacket&, render::DrawRecord&) {};
        for (std::uint32_t k = 0; k < r.packet.draws.size(); ++k) {
            render::PassKind kind = render::PassKind::Scene;
            const Diff s = solo(k, &kind, none, nullptr);
            if (failed)
                return 3;
            if (s.any == 0)
                continue;
            ++differing;
            const std::string sig = signature(r.packet, k, kind);
            auto& entry = by_signature[sig];
            ++entry.first;
            entry.second.any += s.any;
            entry.second.over1 += s.over1;
            entry.second.over8 += s.over8;
            entry.second.largest = std::max(entry.second.largest, s.largest);
            std::printf("  draw %u: differing %zu, >1 %zu, >8 %zu, largest %d | %s\n", k, s.any, s.over1, s.over8,
                        s.largest, sig.c_str());
            if (!variants || varied >= 16)
                continue;
            // Which term of the draw makes the difference: the same draw with one feature taken out at a time.
            ++varied;
            int at = 0;
            solo(k, nullptr, none, &at);
            for (const auto& [name, edit] : kEdits) {
                const Diff v = solo(k, nullptr, edit, nullptr);
                std::printf("      %-18s differing %zu, >1 %zu, largest %d\n", name, v.any, v.over1, v.largest);
            }
        }
        if (failed)
            return 3;
        std::printf("  capture %d: %zu of %zu draws differ alone\n", captures, differing, r.packet.draws.size());
        if (prefix) {
            // Draws [0, k) of every pass, both APIs.
            auto clipped = [&](std::uint32_t k, std::vector<std::uint8_t>* out, Edit edit = nullptr) {
                for (int b = 0; b < 2; ++b) {
                    render::FramePacket p = packets[b];
                    for (render::PassRecord& pass : p.passes)
                        pass.draw_count = pass.first_draw >= k ? 0u : std::min(pass.draw_count, k - pass.first_draw);
                    if (edit != nullptr && k > 0)
                        edit(p, p.draws[k - 1]);
                    if (!backends[b].renderer.render_to_image(p, r.width, r.height, &out[b], &error, false)) {
                        std::fprintf(stderr, "%s prefix %u: %s\n", backends[b].name, k, error.c_str());
                        return false;
                    }
                }
                return true;
            };
            std::size_t before = 0;
            for (std::uint32_t k = 0; k <= r.packet.draws.size(); ++k) {
                std::vector<std::uint8_t> now[2];
                if (!clipped(k, now))
                    return 3;
                const Diff step = compare(now[0], now[1], nullptr);
                if (step.any == before)
                    continue;
                if (k == 0) {
                    std::printf("  prefix 0 (no draw): differing %zu, largest %d\n", step.any, step.largest);
                } else {
                    render::PassKind kind = render::PassKind::Scene;
                    for (const render::PassRecord& pass : r.packet.passes)
                        if (k - 1 >= pass.first_draw && k - 1 < pass.first_draw + pass.draw_count)
                            kind = pass.kind;
                    std::printf("  prefix %u (draw %u added): differing %zu (was %zu), largest %d | %s\n", k, k - 1, step.any,
                                before, step.largest, signature(r.packet, k - 1, kind).c_str());
                    describe(r.packet.draws[k - 1], "      ");
                }
                list_pixels(now[0], now[1], r.width, 8, "      at ");
                std::vector<std::uint8_t> again[2];
                if (!clipped(k, again))
                    return 3;
                std::printf("      rendered again: d3d12 against itself %zu, d3d11 against itself %zu, d3d12 vs d3d11 %zu\n",
                            compare(now[0], again[0], nullptr).any, compare(now[1], again[1], nullptr).any,
                            compare(again[0], again[1], nullptr).any);
                if (k > 0)
                    for (const auto& [name, edit] : kEdits) {
                        std::vector<std::uint8_t> varied_now[2];
                        if (!clipped(k, varied_now, edit))
                            return 3;
                        std::printf("      %-18s differing %zu\n", name, compare(varied_now[0], varied_now[1], nullptr).any);
                    }
                before = step.any;
            }
        }
    }
    if (!error.empty()) {
        std::fprintf(stderr, "stream: %s\n", error.c_str());
        return 3;
    }
    std::printf("replayed %llu events, %llu frames, %d captures, %llu resources not made; all captures: differing %zu, "
                ">1 %zu, >8 %zu, largest %d\n",
                (unsigned long long)events, (unsigned long long)frames, captures, (unsigned long long)failures, all.any,
                all.over1, all.over8, all.largest);
    if (!by_signature.empty()) {
        std::vector<std::pair<std::string, std::pair<std::size_t, Diff>>> rows(by_signature.begin(), by_signature.end());
        std::sort(rows.begin(), rows.end(), [](const auto& a, const auto& b) { return a.second.second.any > b.second.second.any; });
        std::printf("isolated draws that differ, by signature (draws, differing pixels, >1, >8, largest):\n");
        for (const auto& [sig, v] : rows)
            std::printf("  %4zu  %8zu %6zu %6zu %3d  %s\n", v.first, v.second.any, v.second.over1, v.second.over8,
                        v.second.largest, sig.c_str());
    }
    return 0;
}
