// The Direct3D 11 backend's frame recording (render_d3d11/d3d11_renderer.h): a FramePacket planned exactly as the
// Direct3D 12 backend plans it (render/renderer_d3d12.cpp, D3D12Renderer::record - the same views, passes, skin jobs,
// snapshots, histories, glare chain, folds, resolves, compose, present scale and HUD overlay, decided by the same
// rules) and recorded natively on the D3D11 immediate context. Where the D3D12 recording writes a heap index into a
// constant block, this one writes the same marker (0 for "there is one", 0xFFFFFFFF for "none": the shaders test only
// that, shaders/binding.hlsli) and binds the resource at the register its shader declares.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <map>
#include <set>
#include <tuple>

#include "../../include/gekko/display_geometry.h"
#include "render/frame_math.h"
#include "render/profile.h"
#include "render/sampler_table.h"
#include "render/skin_cache.h"  // BoneMatrix, kMaxPaletteBones, SkinnedVertex
#include "render/snapshot_reads.h"
#include "render_d3d11/d3d11_internal.h"
#include "render_d3d11/d3d11_renderer.h"

namespace shadow::render {

using namespace d3d11_detail;

namespace {

constexpr std::uint32_t kNotSkinned = 0xFFFFFFFFu;
// "There is one" in a constant block's resource field (the D3D11 shaders only compare it with kNoShaderResource).
constexpr std::uint32_t kBound = 0u;

std::uint32_t skip_clear_flag(const Recipe& recipe) {
    const bool source_zero = recipe.src == Blend::SrcAlpha || recipe.src == Blend::Zero;
    const bool destination_kept =
        recipe.dst == Blend::InvSrcAlpha || recipe.dst == Blend::One || recipe.dst == Blend::DestAlpha;
    return skip_clear_enabled() && !recipe.depth_write && source_zero && destination_kept ? kSkipClear : 0u;
}

D3D11_RECT to_rect(const PixelBox& box) {
    return D3D11_RECT{static_cast<LONG>(box.left), static_cast<LONG>(box.top), static_cast<LONG>(box.right),
                      static_cast<LONG>(box.bottom)};
}

std::uint32_t float_bits(float f) {
    std::uint32_t u;
    std::memcpy(&u, &f, sizeof(u));
    return u;
}

}  // namespace

bool D3D11Renderer::record(const FramePacket& packet, const Output& output, ID3D11Texture2D* capture,
                           std::string* error, bool commit_history) {
    GEKKO_PROFILE_ZONE("gpu/record");
    ++frame_number_;
    d3d11::FrameGraph& graph = *graph_;
    graph.reset(frame_number_);
    struct GraphEnd {
        d3d11::FrameGraph& graph;
        std::uint64_t frame;
        ~GraphEnd() { graph.reset(frame); }
    } graph_end{graph, frame_number_};
    ID3D11DeviceContext1* const cx = context_.Get();
    bound_pipeline_ = nullptr;
    last_pipeline_ = nullptr;

    TextureDesc output_desc;
    output_desc.width = output.width;
    output_desc.height = output.height;
    output_desc.format = output.format;
    output_desc.clear_color = {packet.background.x, packet.background.y, packet.background.z, 1.0f};
    ResourceId out_id;
    const bool scaled = output.present_width != 0u && output.present_height != 0u &&
                        (output.present_width != output.width || output.present_height != output.height);
    ResourceId present_id = kNoResource;
    if (scaled) {
        TextureDesc present_desc = output_desc;
        present_desc.width = output.present_width;
        present_desc.height = output.present_height;
        present_desc.clear_color = {0.0f, 0.0f, 0.0f, 1.0f};
        if (output.texture != nullptr)
            present_id = graph.import_texture("present", {output.texture, output.rtv, nullptr, present_desc});
        else
            present_id = graph.create_texture("present", present_desc);
        out_id = graph.create_texture("output", output_desc);
    } else if (output.texture != nullptr) {
        out_id = graph.import_texture("output", {output.texture, output.rtv, nullptr, output_desc});
    } else {
        out_id = graph.create_texture("output", output_desc);
    }

    // The frame's light sets: written into the constant ring when a draw first needs them, again after the ring was
    // renamed (a block of an older generation is gone).
    std::vector<LightConstants> light_sets(packet.light_sets.size());
    for (std::size_t i = 0; i < packet.light_sets.size(); ++i)
        fill_light_constants(packet.light_sets[i], &light_sets[i]);
    std::vector<Block> light_blocks(packet.light_sets.size());
    Block no_lights;
    light_generation_ = ~0ull;
    const auto light_block = [&](LightSetId id) -> Block {
        if (constants_.generation() != light_generation_) {
            std::fill(light_blocks.begin(), light_blocks.end(), Block{});
            no_lights = Block{};
            light_generation_ = constants_.generation();
        }
        if (id < light_blocks.size()) {
            if (!light_blocks[id]) {
                light_blocks[id] = constants_.write(cx, &light_sets[id], sizeof(LightConstants), 256);
                if (constants_.generation() != light_generation_) {  // renamed by this very write: it is the newest
                    std::fill(light_blocks.begin(), light_blocks.end(), Block{});
                    no_lights = Block{};
                    light_generation_ = constants_.generation();
                    light_blocks[id] = constants_.write(cx, &light_sets[id], sizeof(LightConstants), 256);
                }
            }
            return light_blocks[id];
        }
        if (!no_lights) {
            const LightConstants empty{};
            no_lights = constants_.write(cx, &empty, sizeof(empty), 256);
            if (constants_.generation() != light_generation_) {
                std::fill(light_blocks.begin(), light_blocks.end(), Block{});
                light_generation_ = constants_.generation();
                no_lights = constants_.write(cx, &empty, sizeof(empty), 256);
            }
        }
        return no_lights;
    };
    const UINT light_constants = static_cast<UINT>((sizeof(LightConstants) + 255u) / 256u * 16u);

    // Deformed draws (as D3D12): one job per (mesh, palette, morph weights); every draw of it reads its output.
    struct SkinJob {
        const MeshSlot* mesh;
        std::vector<Float3x4> palette;  // rebased, kMaxPaletteBones entries (zeros past the skin's bones); empty: none
        std::uint32_t element;
        bool morph;
        float weights[kMaxMorphTargets];
        bool skin;
    };
    {
        std::set<std::tuple<std::uint32_t, std::uint32_t, std::uint32_t>> keys;
        std::uint64_t needed = 0;
        for (const DrawRecord& draw : packet.draws) {
            if (draw.bones.count == 0u && draw.morph.count == 0u)
                continue;
            const MeshSlot* mesh = drawable_mesh(draw.mesh);
            if (mesh == nullptr || mesh->skin_vertices == 0u)
                continue;
            const bool morph = mesh->morph_targets != 0u && draw.morph.count != 0u;
            if (draw.bones.count == 0u && !morph)
                continue;
            if (keys.emplace(draw.mesh.value, draw.bones.count != 0u ? draw.bones.first : ~0u,
                             morph ? draw.morph.first : ~0u).second)
                needed += mesh->skin_vertices;
        }
        std::string grow_error;
        if (needed > skin_capacity_ &&
            !reserve_skin(static_cast<std::uint32_t>(std::min<std::uint64_t>(needed, 0x7FFFFFFFu)), &grow_error))
            std::fprintf(stderr, "[lifted-render] skin cache could not grow to %llu vertices: %s\n",
                         static_cast<unsigned long long>(needed), grow_error.c_str());
    }
    std::uint32_t skin_used = 0;
    std::vector<SkinJob> skin_jobs;
    std::vector<std::uint32_t> skin_element(packet.draws.size(), kNotSkinned);
    std::vector<std::array<float, 3>> skin_origin(packet.draws.size(), std::array<float, 3>{0.0f, 0.0f, 0.0f});
    std::map<std::tuple<std::uint32_t, std::uint32_t, std::uint32_t>, std::array<float, 3>> origin_of;
    std::map<std::tuple<std::uint32_t, std::uint32_t, std::uint32_t>, std::uint32_t> job_of;
    std::uint64_t skinned_vertices = 0, morph_jobs = 0;
    for (std::size_t d = 0; d < packet.draws.size(); ++d) {
        const DrawRecord& draw = packet.draws[d];
        if (draw.bones.count == 0u && draw.morph.count == 0u)
            continue;
        const MeshSlot* mesh = drawable_mesh(draw.mesh);
        const bool morph = mesh != nullptr && mesh->morph_targets != 0u && draw.morph.count != 0u &&
                           std::size_t{draw.morph.first} + draw.morph.count <= packet.morph_weights.size();
        if (draw.bones.count == 0u && !morph)
            continue;
        const auto key = std::make_tuple(draw.mesh.value, draw.bones.count != 0u ? draw.bones.first : ~0u,
                                         morph ? draw.morph.first : ~0u);
        if (const auto found = job_of.find(key); found != job_of.end()) {
            skin_element[d] = found->second;
            skin_origin[d] = origin_of[key];
            continue;
        }
        std::array<float, 3> origin{0.0f, 0.0f, 0.0f};
        std::uint32_t element = kNotSkinned;
        const bool skin = draw.bones.count != 0u;
        const bool palette_ok = mesh != nullptr && mesh->skinned && draw.bones.count <= kMaxPaletteBones &&
                                std::size_t{draw.bones.first} + draw.bones.count <= packet.bones.size();
        if (mesh != nullptr && mesh->skin_vertices != 0u && (skin ? palette_ok : morph)) {
            if (std::uint64_t{skin_used} + mesh->skin_vertices > skin_capacity_) {
                ++render_stats_.skin_overflows;
            } else {
                element = skin_used;
                skin_used += mesh->skin_vertices;
                SkinJob job{mesh, {}, element, morph, {}, skin};
                if (skin) {
                    job.palette.assign(kMaxPaletteBones, Float3x4{});
                    for (Float3x4& b : job.palette)
                        std::memset(b.m, 0, sizeof(b.m));  // entries past the skin's bones read zero
                    std::memcpy(job.palette.data(), &packet.bones[draw.bones.first],
                                std::size_t{draw.bones.count} * sizeof(Float3x4));
                    const auto posed = [](const Float3x4& b) {
                        for (const auto& row : b.m)
                            for (const float value : row)
                                if (value != 0.0f)
                                    return true;
                        return false;
                    };
                    for (std::uint32_t i = 0; i < draw.bones.count; ++i)
                        if (posed(job.palette[i])) {
                            origin = {job.palette[i].m[0][3], job.palette[i].m[1][3], job.palette[i].m[2][3]};
                            break;
                        }
                    for (std::uint32_t i = 0; i < draw.bones.count; ++i)
                        if (posed(job.palette[i]))
                            for (int row = 0; row < 3; ++row)
                                job.palette[i].m[row][3] -= origin[row];
                    skinned_vertices += mesh->skin_vertices;
                }
                if (morph) {
                    for (std::uint32_t t = 0; t < mesh->morph_targets && t < kMaxMorphTargets; ++t)
                        job.weights[t] = t < draw.morph.count ? packet.morph_weights[draw.morph.first + t] : 0.0f;
                    ++morph_jobs;
                }
                skin_jobs.push_back(std::move(job));
            }
        }
        job_of.emplace(key, element);
        origin_of.emplace(key, origin);
        skin_element[d] = element;
        skin_origin[d] = origin;
    }
    const bool skinning = !skin_jobs.empty();
    ResourceId skin_id = kNoResource;
    if (skinning) {
        skin_id = graph.import_buffer("skin cache");
        graph.add_pass(
            "skin", [&](d3d11::PassBuilder& p) { p.write(skin_id, Access::UnorderedAccess, Load::Keep); },
            [this, &skin_jobs](d3d11::PassContext& c) {
                ID3D11DeviceContext1* cl = c.context();
                cl->CSSetShader(cs_skin_.Get(), nullptr, 0);
                ID3D11UnorderedAccessView* uav = skin_uav_.Get();
                cl->CSSetUnorderedAccessViews(0, 1, &uav, nullptr);
                static const std::vector<Float3x4> zero_palette(kMaxPaletteBones, Float3x4{});
                Block zero_block;
                std::uint64_t zero_generation = ~0ull;
                for (const SkinJob& job : skin_jobs) {
                    // root0: source, destination, vertex count, first element; root1: deltas, target count, skinning;
                    // root2 / root3: the weights (shaders/skinning.hlsl, render/skin_cache.cpp dispatch).
                    std::uint32_t root[16] = {kBound, kBound, job.mesh->skin_vertices, job.element};
                    root[4] = job.morph ? kBound : kNoShaderResource;
                    root[5] = job.morph ? job.mesh->morph_targets : 0u;
                    root[6] = job.skin ? 1u : 0u;
                    if (job.morph)
                        for (std::uint32_t t = 0; t < job.mesh->morph_targets && t < 8u; ++t)
                            std::memcpy(&root[8 + t], &job.weights[t], sizeof(float));
                    constants_.reserve(2u * kMaxPaletteBones * sizeof(BoneMatrix) + 512u);
                    Block palette;
                    if (job.skin) {
                        palette = constants_.write(cl, job.palette.data(), kMaxPaletteBones * sizeof(BoneMatrix), 256);
                    } else {
                        if (!zero_block || zero_generation != constants_.generation()) {
                            std::vector<Float3x4> zeros(kMaxPaletteBones);
                            for (Float3x4& b : zeros)
                                std::memset(b.m, 0, sizeof(b.m));
                            zero_block = constants_.write(cl, zeros.data(), kMaxPaletteBones * sizeof(BoneMatrix), 256);
                            zero_generation = constants_.generation();
                        }
                        palette = zero_block;
                    }
                    if (!palette || !set_root(root, true))
                        continue;
                    const UINT first = palette.offset / 16u, count = kMaxPaletteBones * sizeof(BoneMatrix) / 16u;
                    cl->CSSetConstantBuffers1(1, 1, &palette.buffer, &first, &count);
                    ID3D11ShaderResourceView* sources[2] = {job.mesh->skin.Get(),
                                                            job.morph ? job.mesh->morph.Get() : nullptr};
                    cl->CSSetShaderResources(0, 2, sources);
                    cl->Dispatch((job.mesh->skin_vertices + 63) / 64, 1, 1);
                }
                ID3D11UnorderedAccessView* none = nullptr;
                cl->CSSetUnorderedAccessViews(0, 1, &none, nullptr);
                (void)zero_palette;
            });
    }

    // Snapshots, histories, the views' box, the full-resolution HUD - as D3D12.
    std::vector<SnapshotId> pass_snapshot(packet.passes.size(), ~SnapshotId{0});
    std::vector<std::uint8_t> uses_history(packet.views.size(), 0);
    SnapshotId snapshot_count = 0;
    for (std::size_t p = 0; p < packet.passes.size(); ++p) {
        const PassRecord& pass = packet.passes[p];
        if (pass.kind == PassKind::Snapshot)
            pass_snapshot[p] = snapshot_count++;
        if (pass.view >= packet.views.size())
            continue;
        if (pass.kind == PassKind::SaveHistory)
            uses_history[pass.view] = 1;
        for (std::uint32_t d = pass.first_draw; d < pass.first_draw + pass.draw_count && d < packet.draws.size(); ++d) {
            const std::uint32_t im = packet.draws[d].immediate;
            if (im < packet.immediates.size() && packet.immediates[im].source == ImageSource::History)
                uses_history[pass.view] = 1;
        }
    }
    std::vector<ResourceId> snapshot_ids(snapshot_count, kNoResource);
    float box_x = 0.0f, box_y = 0.0f;
    float box_w = static_cast<float>(output.width), box_h = static_cast<float>(output.height);
    if (packet.content_aspect > 0.0f) {
        if (box_w > std::round(box_h * packet.content_aspect)) {
            box_w = std::round(box_h * packet.content_aspect);
            box_x = std::floor((static_cast<float>(output.width) - box_w) * 0.5f);
        } else if (box_h > std::round(box_w / packet.content_aspect)) {
            box_h = std::round(box_w / packet.content_aspect);
            box_y = std::floor((static_cast<float>(output.height) - box_h) * 0.5f);
        }
    }
    const auto view_size = [&](std::size_t v, std::uint32_t* w, std::uint32_t* h) {
        const ViewRecord& view = packet.views[v];
        const float x0 = std::round(view.rect.x * box_w), y0 = std::round(view.rect.y * box_h);
        const float x1 = std::round((view.rect.x + view.rect.width) * box_w);
        const float y1 = std::round((view.rect.y + view.rect.height) * box_h);
        *w = static_cast<std::uint32_t>(std::max(1.0f, x1 - x0));
        *h = static_cast<std::uint32_t>(std::max(1.0f, y1 - y0));
    };
    std::vector<std::uint8_t> hud_deferred;
    bool hud_overlay = false;
    gekko::PixelSize hud_place{};
    if (scaled && output.texture != nullptr && hud_overlay_enabled()) {
        const double picture_aspect = output.picture_aspect;
        hud_place = gekko::fit_aspect({output.present_width, output.present_height},
                                      picture_aspect > 0.0 ? picture_aspect
                                                           : static_cast<double>(output.width) / output.height);
        if (hud_place.width != output.width || hud_place.height != output.height) {
            hud_deferred.assign(packet.draws.size(), std::uint8_t{0});
            for (std::size_t v = 0; v < packet.views.size(); ++v) {
                bool open = true;
                for (std::size_t p = packet.passes.size(); open && p-- > 0;) {
                    const PassRecord& pass = packet.passes[p];
                    if (pass.view != v)
                        continue;
                    if (pass.kind != PassKind::Scene) {
                        open = false;
                        break;
                    }
                    for (std::uint32_t k = pass.draw_count; open && k-- > 0;) {
                        const std::uint32_t d = pass.first_draw + k;
                        if (d >= packet.draws.size()) {
                            open = false;
                            break;
                        }
                        const DrawRecord& draw = packet.draws[d];
                        const ImmediateDraw* im =
                            draw.immediate < packet.immediates.size() ? &packet.immediates[draw.immediate] : nullptr;
                        if (draw.particles != kNoParticles || im == nullptr || im->space != Space::Canvas ||
                            im->source != ImageSource::Texture) {
                            open = false;
                            break;
                        }
                        hud_deferred[d] = 1u;
                        hud_overlay = true;
                    }
                }
            }
        }
    }
    std::vector<TexelRect> snapshot_region(snapshot_count);
    std::vector<std::uint8_t> snapshot_whole(snapshot_count, 0);
    {
        std::vector<std::size_t> snapshot_view(snapshot_count, packet.views.size());
        for (std::size_t p = 0; p < packet.passes.size(); ++p)
            if (pass_snapshot[p] < snapshot_count)
                snapshot_view[pass_snapshot[p]] = packet.passes[p].view;
        for (const PassRecord& pass : packet.passes) {
            if (pass.view >= packet.views.size())
                continue;
            std::uint32_t width = 0, height = 0;
            view_size(pass.view, &width, &height);
            const Canvas& canvas = packet.views[pass.view].canvas;
            for (std::uint32_t d = pass.first_draw; d < pass.first_draw + pass.draw_count && d < packet.draws.size();
                 ++d) {
                const std::uint32_t i = packet.draws[d].immediate;
                if (i >= packet.immediates.size())
                    continue;
                const ImmediateDraw& im = packet.immediates[i];
                if (im.source != ImageSource::Snapshot || im.snapshot >= snapshot_count ||
                    snapshot_whole[im.snapshot] != 0u)
                    continue;
                bool bounded = im.space == Space::Canvas && snapshot_view[im.snapshot] == pass.view &&
                               std::size_t{im.first_vertex} + im.vertex_count <= packet.immediate_vertices.size() &&
                               std::size_t{im.first_index} + im.index_count <= packet.immediate_indices.size();
                if (bounded) {
                    Mat4 placement;
                    if (im.region != kNoRegion && im.region < packet.canvas_regions.size()) {
                        PixelBox unused;
                        region_projection(canvas, packet.canvas_regions[im.region], im.anchor,
                                          static_cast<float>(width), static_cast<float>(height), &placement, &unused);
                    } else {
                        placement = canvas_projection(canvas, im.anchor, static_cast<float>(width),
                                                      static_cast<float>(height));
                    }
                    const Mat4 clip = multiply(placement, from3x4(packet.draws[d].world));
                    const float position[3][4] = {{clip.m[0][0], clip.m[0][1], clip.m[0][2], clip.m[0][3]},
                                                  {clip.m[1][0], clip.m[1][1], clip.m[1][2], clip.m[1][3]},
                                                  {clip.m[3][0], clip.m[3][1], clip.m[3][2], clip.m[3][3]}};
                    const auto rows = canvas_image_rows(placement);
                    const float uv[2][4] = {{rows[0][0], rows[0][1], rows[0][2], rows[0][3]},
                                            {rows[1][0], rows[1][1], rows[1][2], rows[1][3]}};
                    bounded = grow_sampled_texels(
                        im.topology, &packet.immediate_vertices[im.first_vertex], im.vertex_count,
                        im.index_count != 0u ? &packet.immediate_indices[im.first_index] : nullptr, im.index_count,
                        position, uv, width, height, &snapshot_region[im.snapshot]);
                }
                if (!bounded)
                    snapshot_whole[im.snapshot] = 1;
            }
        }
    }
    std::vector<std::uint32_t> snapshot_order(snapshot_count, 0u);
    std::uint32_t snapshot_fills = 0;
    struct SnapshotTable {
        const std::vector<ResourceId>* ids;
        const std::vector<std::uint32_t>* order;
        std::uint32_t seen;
        std::size_t size() const noexcept { return ids->size(); }
        ResourceId operator[](std::size_t i) const noexcept {
            return (*order)[i] != 0u && (*order)[i] <= seen ? (*ids)[i] : kNoResource;
        }
    };
    if (histories_.size() < packet.views.size())
        histories_.resize(packet.views.size());
    std::vector<ResourceId> history_ids(packet.views.size(), kNoResource);
    std::vector<std::uint8_t> history_saved(packet.views.size(), 0);
    std::uint64_t snapshots = 0;

    struct ViewTargets {
        ResourceId colour = kNoResource, depth = kNoResource, resolved = kNoResource;
        D3D11_VIEWPORT viewport{};
        D3D11_RECT scissor{};
        Mat4 view;
        Mat4 view_projection;
    };
    std::vector<ViewTargets> views(packet.views.size());
    std::vector<std::size_t> fold_into(packet.views.size(), SIZE_MAX);
    if (fold_under() && msaa_ > 1u) {
        const auto rect_of = [&](std::size_t v) {
            const ViewRect& r = packet.views[v].rect;
            return std::array<float, 4>{box_x + std::round(r.x * box_w), box_y + std::round(r.y * box_h),
                                        box_x + std::round((r.x + r.width) * box_w),
                                        box_y + std::round((r.y + r.height) * box_h)};
        };
        for (std::size_t w = 1; w < packet.views.size(); ++w) {
            if (!packet.views[w].over_views || fold_into[w - 1] != SIZE_MAX)
                continue;
            const std::array<float, 4> over = rect_of(w);
            bool alone = rect_of(w - 1) == over;
            for (std::size_t u = 0; alone && u + 1 < w; ++u) {
                const std::array<float, 4> r = rect_of(u);
                alone = !(r[0] < over[2] && r[2] > over[0] && r[1] < over[3] && r[3] > over[1]);
            }
            for (std::size_t x = w + 1; alone && x < packet.views.size(); ++x) {
                const std::array<float, 4> r = rect_of(x);
                alone = !(packet.views[x].over_views && r[0] < over[2] && r[2] > over[0] && r[1] < over[3] &&
                          r[3] > over[1]);
            }
            if (alone)
                fold_into[w - 1] = w;
        }
    }
    std::uint64_t draws = 0, skipped = 0, particles = 0, glares = 0, immediates = 0;
    const auto skip = [&](SkipReason reason, std::uint32_t draw_index) {
        ++skipped;
        const std::uint64_t total = ++render_stats_.skipped_by_reason[static_cast<std::size_t>(reason)];
        if (render_stats_.skipped_draws_total + skipped <= 16)
            std::fprintf(stderr, "[lifted-render] skipped draw: frame %llu draw %u reason %s (%llu of this reason)\n",
                         static_cast<unsigned long long>(render_stats_.frames + 1), draw_index,
                         skip_reason_name(reason), static_cast<unsigned long long>(total));
    };
    // A draw block written into the constant ring and bound at `slot` of the vertex and pixel stages. D3D11.1 binds
    // constant ranges in 256-byte units: the block takes its whole bound window in the ring (DrawConstants is 272
    // bytes with Far World's fog fields, so 512), and the window never reaches past the buffer's end.
    const auto bind_block = [this, cx](UINT slot, const void* data, std::uint32_t bytes) {
        const std::uint32_t window = (bytes + 255u) / 256u * 256u;
        const Block block = constants_.write(cx, data, bytes, 256, window);
        if (!block)
            return false;
        const UINT first = block.offset / 16u, count = window / 16u;
        cx->VSSetConstantBuffers1(slot, 1, &block.buffer, &first, &count);
        cx->PSSetConstantBuffers1(slot, 1, &block.buffer, &first, &count);
        return true;
    };
    const auto bind_ps_texture = [cx](UINT slot, ID3D11ShaderResourceView* srv, ID3D11SamplerState* filter) {
        cx->PSSetShaderResources(slot, 1, &srv);
        if (filter != nullptr)
            cx->PSSetSamplers(slot, 1, &filter);
    };
    const std::uint32_t point_clamp = sampler_index(Filter::Point, Address::Clamp, Address::Clamp);
    const std::uint32_t linear_clamp = sampler_index(Filter::Linear, Address::Clamp, Address::Clamp);

    for (std::size_t v = 0; v < packet.views.size(); ++v) {
        const ViewRecord& view = packet.views[v];
        bool view_depth_set = false;
        float view_depth_near = 1.0f, view_depth_far = 10000.0f;
        for (const PassRecord& p : packet.passes) {
            if (p.view == v && p.has_camera && !p.camera.parallel) {
                view_depth_near = p.camera.near_plane;
                view_depth_far = p.camera.far_plane;
                view_depth_set = true;
                break;
            }
        }
        const float x0 = box_x + std::round(view.rect.x * box_w);
        const float y0 = box_y + std::round(view.rect.y * box_h);
        const float x1 = box_x + std::round((view.rect.x + view.rect.width) * box_w);
        const float y1 = box_y + std::round((view.rect.y + view.rect.height) * box_h);
        const auto width = static_cast<std::uint32_t>(std::max(1.0f, x1 - x0));
        const auto height = static_cast<std::uint32_t>(std::max(1.0f, y1 - y0));
        ViewTargets& t = views[v];
        TextureDesc colour;
        colour.width = width;
        colour.height = height;
        colour.format = options_.scene_format;
        colour.samples = msaa_;
        colour.clear_color = {packet.background.x, packet.background.y, packet.background.z, 1.0f};
        TextureDesc depth = colour;
        depth.format = kSceneDepthFormat;
        TextureDesc resolved = colour;
        resolved.samples = 1;
        if (t.colour == kNoResource)
            t.colour = graph.create_texture("view colour", colour);
        t.depth = graph.create_texture("view depth", depth);
        t.viewport = D3D11_VIEWPORT{x0, y0, x1 - x0, y1 - y0, 0.0f, 1.0f};
        t.scissor = D3D11_RECT{static_cast<LONG>(x0), static_cast<LONG>(y0), static_cast<LONG>(x1), static_cast<LONG>(y1)};
        t.view = view_of(view.camera);
        const float view_canvas_aspect =
            canvas_aspect_of(view.canvas, static_cast<float>(width), static_cast<float>(height));
        Camera projection_camera = view.camera;  // Far World: no far plane (frame_math.h far_world_projection)
        far_world_projection(&projection_camera, packet.far_world);
        t.view_projection =
            multiply(projection_of(projection_camera, static_cast<float>(width) / height, view_canvas_aspect), t.view);

        bool history_valid = false;
        if (uses_history[v] != 0u) {
            History& h = histories_[v];
            if (!h.target.texture || h.width != width || h.height != height) {
                h = History{};
                if (!d3d11::create_target(device_.Get(), resolved, "view history", &h.target, error))
                    return false;
                h.width = width;
                h.height = height;
            }
            history_ids[v] = graph.import_texture(
                "view history", {h.target.texture.Get(), h.target.rtv.Get(), h.target.srv.Get(), resolved});
            history_valid = h.valid;
        }

        bool first = true;
        bool colour_ready = false;
        if (view.over_views && v > 0 && fold_into[v - 1] == v) {
            colour_ready = true;
            ++render_stats_.views_over_views;
            ++render_stats_.views_folded;
        } else if (view.over_views && v > 0) {
            std::vector<std::size_t> under;
            for (std::size_t u = 0; u < v; ++u) {
                const D3D11_VIEWPORT& w = views[u].viewport;
                if (w.TopLeftX < x1 && w.TopLeftX + w.Width > x0 && w.TopLeftY < y1 && w.TopLeftY + w.Height > y0)
                    under.push_back(u);
            }
            const ResourceId target = t.colour;
            graph.add_pass(
                "views under",
                [&](d3d11::PassBuilder& p) {
                    for (const std::size_t u : under)
                        p.read(views[u].resolved, Access::ShaderRead);
                    p.write(target, Access::RenderTarget, Load::Clear);
                },
                [this, &views, under, target, x0, y0, width, height, point_clamp](d3d11::PassContext& c) {
                    ID3D11DeviceContext1* cl = c.context();
                    ID3D11RenderTargetView* rtv = c.rtv(target);
                    cl->OMSetRenderTargets(1, &rtv, nullptr);
                    bind_screen(Screen::Under, false);
                    const D3D11_RECT whole{0, 0, static_cast<LONG>(width), static_cast<LONG>(height)};
                    ID3D11SamplerState* filter = sampler(point_clamp);
                    cl->PSSetSamplers(0, 1, &filter);
                    for (const std::size_t u : under) {
                        const D3D11_VIEWPORT& w = views[u].viewport;
                        const D3D11_VIEWPORT at{w.TopLeftX - x0, w.TopLeftY - y0, w.Width, w.Height, 0.0f, 1.0f};
                        c.set_viewport(at, whole);
                        std::uint32_t root[16] = {};
                        root[4] = kBound;
                        root[5] = point_clamp;
                        set_root(root, false);
                        ID3D11ShaderResourceView* srv = c.srv(views[u].resolved);
                        cl->PSSetShaderResources(0, 1, &srv);
                        cl->Draw(3, 0);
                    }
                });
            colour_ready = true;
            ++render_stats_.views_over_views;
        }
        const float aspect = static_cast<float>(width) / static_cast<float>(height);

        // The deterministic resolve (PSResolve), or a copy of a single-sampled target; `region`: only those texels.
        auto add_resolve = [&](const char* name, ResourceId from, const TextureDesc& from_desc, ResourceId into,
                               const TexelRect* region = nullptr) {
            const bool part = region != nullptr;
            const TexelRect rect = part ? *region : TexelRect{};
            if (from_desc.samples <= 1) {
                graph.add_pass(
                    name,
                    [&](d3d11::PassBuilder& p) {
                        p.read(from, Access::CopySource);
                        p.write(into, Access::CopyDest, Load::Discard);
                    },
                    [from, into, part, rect](d3d11::PassContext& c) {
                        if (!part) {
                            c.context()->CopyResource(c.texture(into), c.texture(from));
                            return;
                        }
                        const D3D11_BOX box{static_cast<UINT>(rect.left), static_cast<UINT>(rect.top), 0,
                                            static_cast<UINT>(rect.right), static_cast<UINT>(rect.bottom), 1};
                        c.context()->CopySubresourceRegion(c.texture(into), 0, box.left, box.top, 0, c.texture(from), 0,
                                                           &box);
                    });
                return;
            }
            const std::uint32_t samples = from_desc.samples;
            const std::uint32_t low_byte = std::strcmp(name, "resolve") == 0 ? resolve_low_byte() : 0u;
            graph.add_pass(
                name,
                [&](d3d11::PassBuilder& p) {
                    p.read(from, Access::ShaderRead);
                    p.write(into, Access::RenderTarget, Load::Discard);
                },
                [this, from, into, samples, part, rect, low_byte](d3d11::PassContext& c) {
                    ID3D11DeviceContext1* cl = c.context();
                    ID3D11RenderTargetView* rtv = c.rtv(into);
                    cl->OMSetRenderTargets(1, &rtv, nullptr);
                    c.full_viewport(into);
                    if (part) {
                        const D3D11_RECT scissor{rect.left, rect.top, rect.right, rect.bottom};
                        cl->RSSetScissorRects(1, &scissor);
                    }
                    bind_screen(Screen::Resolve, false);
                    std::uint32_t root[16] = {};
                    root[4] = kBound;   // root1.x: the multisampled source (t3)
                    root[5] = samples;  // root1.y
                    root[12] = low_byte;  // root3.x: diagnostics only
                    set_root(root, false);
                    ID3D11ShaderResourceView* srv = c.srv(from);
                    cl->PSSetShaderResources(3, 1, &srv);
                    cl->Draw(3, 0);
                });
        };

        auto add_draw_pass = [&](const PassRecord* pass, const char* name, ResourceId target,
                                 const TextureDesc& target_desc, Load target_load, bool glare_sources,
                                 ResourceId glare_tiles = kNoResource) {
            const Load depth_load = first ? Load::Clear : Load::Keep;
            first = false;
            const Camera& camera = pass != nullptr && pass->has_camera ? pass->camera : view.camera;
            const Mat4 pass_view = view_of(camera);
            Camera depth_camera = camera;
            if (!camera.parallel && view_depth_set) {
                depth_camera.near_plane = view_depth_near;
                depth_camera.far_plane = view_depth_far;
            }
            // Far World: no far plane (depth = near / z); canvas depths follow (frame_math.h far_world_projection).
            const float canvas_depth = far_world_projection(&depth_camera, packet.far_world);
            const Mat4 pass_view_projection = multiply(projection_of(depth_camera, aspect, view_canvas_aspect), pass_view);
            std::array<Mat4, kAnchorCount> canvas_placement;
            std::array<D3D11_RECT, kAnchorCount> canvas_scissor;
            for (std::size_t a = 0; a < canvas_placement.size(); ++a) {
                Mat4 p = canvas_projection(view.canvas, static_cast<Anchor>(a), static_cast<float>(width),
                                           static_cast<float>(height));
                if (canvas_depth != 1.0f)
                    p.m[2][2] *= canvas_depth;
                canvas_placement[a] = p;
                canvas_scissor[a] = to_rect(shadow::render::canvas_scissor(
                    view.canvas, static_cast<Anchor>(a), p, static_cast<float>(width), static_cast<float>(height)));
            }
            const D3D11_RECT full_scissor{0, 0, static_cast<LONG>(width), static_cast<LONG>(height)};
            const SnapshotTable pass_snapshots{&snapshot_ids, &snapshot_order, snapshot_fills};
            const ResourceId history = history_valid ? history_ids[v] : kNoResource;
            const bool read_only_depth = glare_sources && !options_.debug_writable_source_depth;
            graph.add_pass(
                name,
                [&](d3d11::PassBuilder& p) {
                    p.write(target, Access::RenderTarget, target_load);
                    if (glare_tiles != kNoResource)
                        p.write(glare_tiles, Access::UnorderedAccess, Load::Keep);
                    if (read_only_depth)
                        p.read(t.depth, Access::DepthRead);
                    else
                        p.write(t.depth, Access::DepthWrite, depth_load);
                    if (skinning)
                        p.read(skin_id, Access::VertexRead);
                    if (pass == nullptr)
                        return;
                    std::vector<ResourceId> images;
                    for (std::uint32_t d = pass->first_draw; d < pass->first_draw + pass->draw_count; ++d) {
                        const std::uint32_t im = packet.draws[d].immediate;
                        if (im >= packet.immediates.size())
                            continue;
                        const ImmediateDraw& draw = packet.immediates[im];
                        ResourceId image = kNoResource;
                        if (draw.source == ImageSource::Snapshot && draw.snapshot < pass_snapshots.size())
                            image = pass_snapshots[draw.snapshot];
                        else if (draw.source == ImageSource::History)
                            image = history;
                        if (image != kNoResource && std::find(images.begin(), images.end(), image) == images.end())
                            images.push_back(image);
                    }
                    for (const ResourceId image : images)
                        p.read(image, Access::ShaderRead);
                },
                [this, pass, &packet, &t, &draws, &skip, &particles, &immediates, &hud_deferred, &light_block,
                 &bind_block, &bind_ps_texture, light_constants, target, target_desc, glare_sources, glare_tiles,
                 read_only_depth, pass_view, pass_view_projection, canvas_placement, canvas_depth, canvas_scissor,
                 full_scissor, pass_snapshots, history, &skin_element, &skin_origin](d3d11::PassContext& c) {
                    if (pass == nullptr)
                        return;
                    const TextureDesc& colour = target_desc;
                    ID3D11DeviceContext1* cl = c.context();
                    ID3D11RenderTargetView* rtv = c.rtv(target);
                    ID3D11DepthStencilView* dsv = read_only_depth ? c.dsv_read_only(t.depth) : c.dsv(t.depth);
                    // TEMPORARY probe (dx11-parity): 1 = the sources by the plain shaders, every tile marked.
                    const bool tiles = glare_tiles != kNoResource && tiles_probe() != 1u;
                    if (tiles) {
                        // G2: the tile marks at u1, after the one render target (glare_tiles.hlsli).
                        ID3D11UnorderedAccessView* uav = c.uav(glare_tiles);
                        cl->OMSetRenderTargetsAndUnorderedAccessViews(1, &rtv, dsv, 1, 1, &uav, nullptr);
                    } else {
                        cl->OMSetRenderTargets(1, &rtv, dsv);
                    }
                    c.full_viewport(target);
                    cl->RSSetScissorRects(1, &full_scissor);
                    D3D11_PRIMITIVE_TOPOLOGY topology = D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST;
                    cl->IASetPrimitiveTopology(topology);
                    bound_pipeline_ = nullptr;
                    // What is bound at t0 / s0 / t1 / s1 and b1 now (redundant binds are skipped).
                    ID3D11ShaderResourceView* bound_t0 = reinterpret_cast<ID3D11ShaderResourceView*>(~std::uintptr_t{0});
                    ID3D11SamplerState* bound_s0 = nullptr;
                    Block bound_lights;
                    std::uint64_t bound_lights_generation = ~0ull;
                    const auto texture0 = [&](ID3D11ShaderResourceView* srv, std::uint32_t sampler_slot) {
                        if (srv != bound_t0) {
                            cl->PSSetShaderResources(0, 1, &srv);
                            bound_t0 = srv;
                        }
                        ID3D11SamplerState* filter = sampler(sampler_slot);
                        if (filter != bound_s0) {
                            cl->PSSetSamplers(0, 1, &filter);
                            bound_s0 = filter;
                        }
                    };
                    for (std::uint32_t d = pass->first_draw; d < pass->first_draw + pass->draw_count; ++d) {
                        if (!hud_deferred.empty() && hud_deferred[d] != 0u)
                            continue;
                        const DrawRecord& draw = packet.draws[d];
                        Recipe base_recipe = draw.recipe;
                        if (glare_sources)
                            base_recipe.depth_write = false;
                        if (draw.particles != kNoParticles) {
                            const ParticleBatch* batch = draw.particles < packet.particle_batches.size()
                                                             ? &packet.particle_batches[draw.particles]
                                                             : nullptr;
                            const Pipeline* pipeline =
                                mesh_pipeline(Program::Particles, base_recipe, colour.samples, false, tiles, false, false);
                            if (batch == nullptr || batch->count == 0 ||
                                std::size_t{batch->first} + batch->count > packet.particles.size() || pipeline == nullptr) {
                                skip(pipeline == nullptr ? SkipReason::ParticlePipeline : SkipReason::ParticleBatch, d);
                                continue;
                            }
                            const auto bytes = static_cast<std::uint32_t>(std::uint64_t{batch->count} * sizeof(Particle));
                            const Block records = vertices_.write(cl, &packet.particles[batch->first], bytes, 16);
                            if (!records) {
                                skip(SkipReason::ParticleUpload, d);
                                continue;
                            }
                            ParticleConstants constants{};
                            store_column_major(pass_view_projection, constants.view_projection);
                            constants.right[0] = batch->right.x;
                            constants.right[1] = batch->right.y;
                            constants.right[2] = batch->right.z;
                            constants.up[0] = batch->up.x;
                            constants.up[1] = batch->up.y;
                            constants.up[2] = batch->up.z;
                            constants.colour[0] = batch->colour.x;
                            constants.colour[1] = batch->colour.y;
                            constants.colour[2] = batch->colour.z;
                            constants.colour[3] = batch->colour.w;
                            const TextureSlot* texture = drawable_texture(batch->texture);
                            constants.texture = texture != nullptr ? kBound : kNoShaderResource;
                            constants.sampler = sampler_index(batch->sampler.filter, batch->sampler.u, batch->sampler.v);
                            constants.flags =
                                (batch->particle_colours ? kParticleColours : 0u) | skip_clear_flag(base_recipe);
                            constants.cutoff = draw.recipe.alpha_cutoff > 0.0f ? draw.recipe.alpha_cutoff : -1.0f;
                            fill_fog(&constants, draw.recipe, base_recipe.dst);  // incl. Far World void curve
                            if (!bind_block(2, &constants, sizeof(constants))) {
                                skip(SkipReason::ParticleUpload, d);
                                continue;
                            }
                            bind(pipeline);
                            texture0(texture != nullptr ? texture->texture.srv.Get() : nullptr, constants.sampler);
                            const UINT stride = sizeof(Particle), offset = records.offset;
                            cl->IASetVertexBuffers(0, 1, &records.buffer, &stride, &offset);
                            if (topology != D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST) {
                                topology = D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST;
                                cl->IASetPrimitiveTopology(topology);
                            }
                            cl->DrawInstanced(6, batch->count, 0, 0);
                            if (tiles_probe() == 3u)  // TEMPORARY probe: the driver's batch ends after every draw
                                cl->Flush();
                            ++draws;
                            particles += batch->count;
                            continue;
                        }
                        if (draw.immediate != kNoImmediate) {
                            const ImmediateDraw* im = draw.immediate < packet.immediates.size()
                                                          ? &packet.immediates[draw.immediate]
                                                          : nullptr;
                            const bool lines = im != nullptr && (im->topology == Topology::Lines ||
                                                                 im->topology == Topology::LineStrip);
                            const Pipeline* pipeline =
                                mesh_pipeline(Program::Immediate, base_recipe, colour.samples, lines, tiles, false, false);
                            if (im == nullptr || pipeline == nullptr || im->vertex_count == 0 ||
                                std::size_t{im->first_vertex} + im->vertex_count > packet.immediate_vertices.size() ||
                                std::size_t{im->first_index} + im->index_count > packet.immediate_indices.size()) {
                                skip(im != nullptr && pipeline == nullptr ? SkipReason::ImmediatePipeline
                                                                          : SkipReason::ImmediateInvalid, d);
                                continue;
                            }
                            ID3D11ShaderResourceView* image = nullptr;
                            if (im->source == ImageSource::Texture) {
                                const TextureSlot* texture = drawable_texture(im->texture);
                                image = texture != nullptr ? texture->texture.srv.Get() : nullptr;
                            } else {
                                const ResourceId source = im->source == ImageSource::History ? history
                                                          : im->snapshot < pass_snapshots.size()
                                                              ? pass_snapshots[im->snapshot]
                                                              : kNoResource;
                                if (source == kNoResource) {
                                    skip(SkipReason::ImmediateImage, d);
                                    ++render_stats_.image_misses;
                                    continue;
                                }
                                image = c.srv(source);
                            }
                            const auto vertex_bytes =
                                static_cast<std::uint32_t>(std::uint64_t{im->vertex_count} * sizeof(ImmediateVertex));
                            const auto index_bytes =
                                static_cast<std::uint32_t>(std::uint64_t{im->index_count} * sizeof(std::uint32_t));
                            vertices_.reserve(vertex_bytes + index_bytes + 64u);
                            const Block vertices =
                                vertices_.write(cl, &packet.immediate_vertices[im->first_vertex], vertex_bytes, 16);
                            const Block indices =
                                im->index_count != 0
                                    ? vertices_.write(cl, &packet.immediate_indices[im->first_index], index_bytes, 16)
                                    : Block{};
                            // The indices' write may have renamed the ring: then the vertices go again after them.
                            Block vertices_now = vertices;
                            if (im->index_count != 0 && indices && indices.offset == 0u)
                                vertices_now = vertices_.write(cl, &packet.immediate_vertices[im->first_vertex],
                                                               vertex_bytes, 16);
                            if (!vertices_now || (im->index_count != 0 && !indices)) {
                                skip(SkipReason::ImmediateUpload, d);
                                continue;
                            }
                            ImmediateConstants constants{};
                            Mat4 region_placement;
                            PixelBox region_box;
                            const bool in_region = im->space == Space::Canvas && im->region != kNoRegion &&
                                                   im->region < packet.canvas_regions.size();
                            if (in_region)
                                region_projection(packet.views[pass->view].canvas, packet.canvas_regions[im->region],
                                                  im->anchor, static_cast<float>(colour.width),
                                                  static_cast<float>(colour.height), &region_placement, &region_box);
                            if (in_region && canvas_depth != 1.0f)
                                region_placement.m[2][2] *= canvas_depth;  // Far World (canvas_depth_scale)
                            const D3D11_RECT region_scissor = to_rect(region_box);
                            const Mat4& placement = in_region ? region_placement
                                                    : im->space == Space::Canvas
                                                        ? canvas_placement[static_cast<std::size_t>(im->anchor)]
                                                        : pass_view_projection;
                            store_column_major(multiply(placement, from3x4(draw.world)), constants.world_view_projection);
                            constants.uv_row[0][0] = 1.0f;
                            constants.uv_row[1][1] = 1.0f;
                            if (im->space == Space::Canvas && im->source != ImageSource::Texture) {
                                const auto rows = canvas_image_rows(placement);
                                for (int r = 0; r < 2; ++r)
                                    for (int k = 0; k < 4; ++k)
                                        constants.uv_row[r][k] = rows[r][k];
                            }
                            constants.texture = image != nullptr ? kBound : kNoShaderResource;
                            constants.sampler = sampler_index(im->sampler.filter, im->sampler.u, im->sampler.v);
                            constants.cutoff = base_recipe.alpha_cutoff > 0.0f ? base_recipe.alpha_cutoff : -1.0f;
                            constants.flags = skip_clear_flag(base_recipe);
                            fill_fog(&constants, base_recipe, base_recipe.dst);  // incl. Far World void curve
                            if (!bind_block(2, &constants, sizeof(constants))) {
                                skip(SkipReason::ImmediateUpload, d);
                                continue;
                            }
                            bind(pipeline);
                            texture0(image, constants.sampler);
                            const D3D11_PRIMITIVE_TOPOLOGY wanted = to_d3d11(im->topology);
                            if (wanted != topology) {
                                topology = wanted;
                                cl->IASetPrimitiveTopology(topology);
                            }
                            const UINT stride = sizeof(ImmediateVertex), offset = vertices_now.offset;
                            cl->IASetVertexBuffers(0, 1, &vertices_now.buffer, &stride, &offset);
                            const bool on_canvas = im->space == Space::Canvas;
                            if (on_canvas)
                                cl->RSSetScissorRects(1, in_region ? &region_scissor
                                                                   : &canvas_scissor[static_cast<std::size_t>(im->anchor)]);
                            if (im->index_count != 0) {
                                cl->IASetIndexBuffer(indices.buffer, DXGI_FORMAT_R32_UINT, indices.offset);
                                cl->DrawIndexed(im->index_count, 0, 0);
                                if (tiles_probe() == 3u)  // TEMPORARY probe: the driver's batch ends after every draw
                                    cl->Flush();
                            } else {
                                cl->Draw(im->vertex_count, 0);
                                if (tiles_probe() == 3u)  // TEMPORARY probe: the driver's batch ends after every draw
                                    cl->Flush();
                            }
                            if (on_canvas)
                                cl->RSSetScissorRects(1, &full_scissor);
                            ++draws;
                            ++immediates;
                            continue;
                        }
                        const MeshSlot* mesh = drawable_mesh(draw.mesh);
                        if (mesh == nullptr || draw.submesh >= mesh->submeshes.size()) {
                            skip(SkipReason::MeshMissing, d);
                            continue;
                        }
                        const assets::MeshData::Submesh& sub = mesh->submeshes[draw.submesh];
                        if (sub.index_count == 0)
                            continue;
                        const std::uint32_t skinned = skin_element[d];
                        if (draw.bones.count != 0u && skinned == kNotSkinned) {
                            skip(SkipReason::SkinMissing, d);
                            continue;
                        }
                        const Material& material = draw.material;
                        DrawConstants constants{};
                        Float3x4 world3 = draw.world;
                        if (skinned != kNotSkinned && draw.bones.count != 0u) {
                            world3 = Float3x4{};
                            for (int row = 0; row < 3; ++row)
                                world3.m[row][3] = skin_origin[d][row];
                        }
                        const Mat4 world = from3x4(world3);
                        const Mat4 wvp = multiply(pass_view_projection, world);
                        const Mat4 world_view = multiply(pass_view, world);
                        for (int col = 0; col < 4; ++col)
                            for (int row = 0; row < 4; ++row)
                                constants.world_view_projection[col * 4 + row] = wvp.m[row][col];
                        for (int row = 0; row < 3; ++row)
                            for (int col = 0; col < 4; ++col) {
                                constants.world_row[row][col] = world3.m[row][col];
                                constants.view_row[row][col] = col < 3 ? world_view.m[row][col] : 0.0f;
                            }
                        constants.colour[0] = material.colour.x;
                        constants.colour[1] = material.colour.y;
                        constants.colour[2] = material.colour.z;
                        constants.colour[3] = material.colour.w;
                        for (int row = 0; row < 2; ++row)
                            for (int col = 0; col < 3; ++col)
                                constants.uv_row[row][col] = material.uv_transform[row][col];
                        const TextureSlot* texture = drawable_texture(material.texture);
                        constants.texture = texture != nullptr ? kBound : kNoShaderResource;
                        constants.sampler = sampler_index(material.sampler.filter, material.sampler.u, material.sampler.v);
                        constants.flags = flags_of(material) | skip_clear_flag(base_recipe);
                        constants.uv_set = 0;
                        constants.cutoff = draw.recipe.alpha_cutoff > 0.0f ? draw.recipe.alpha_cutoff : -1.0f;
                        constants.ka = material.ka;
                        constants.coefficient = 0.0f;
                        fill_fog(&constants, draw.recipe, base_recipe.dst);  // incl. Far World void curve
                        constants.dissolve = material.dissolve;

                        // Streams: 0 position + normal (the skin cache's element when deformed), 1 the attributes;
                        // the 32-bit indices - all in the mesh's one buffer (G13).
                        ID3D11Buffer* buffers[2] = {skinned != kNotSkinned ? skin_buffer_.Get() : mesh->streams.Get(),
                                                    mesh->streams.Get()};
                        const UINT strides[2] = {sizeof(PositionVertex), sizeof(AttributeVertex)};
                        const UINT offsets[2] = {skinned != kNotSkinned ? skinned * static_cast<UINT>(sizeof(SkinnedVertex))
                                                                        : 0u,
                                                 mesh->attributes_offset};
                        cl->IASetVertexBuffers(0, 2, buffers, strides, offsets);
                        cl->IASetIndexBuffer(mesh->streams.Get(), DXGI_FORMAT_R32_UINT, mesh->indices_offset);
                        if (topology != D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST) {
                            topology = D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST;
                            cl->IASetPrimitiveTopology(topology);
                        }
                        auto issue = [&](Program program, const Recipe& recipe, const DrawConstants& block_data,
                                         ID3D11ShaderResourceView* srv, bool plain = false) {
                            const Pipeline* pipeline =
                                mesh_pipeline(program, recipe, colour.samples, false, tiles, plain, false);
                            if (pipeline == nullptr) {
                                skip(SkipReason::MeshPipeline, d);
                                return;
                            }
                            // The light set and the draw block after one reserve: neither renames the other away.
                            // (draw block window rounded to 256 bytes, plus up to 255 bytes of alignment each)
                            constants_.reserve(2u * static_cast<std::uint32_t>(sizeof(LightConstants)) + 512u +
                                               (static_cast<std::uint32_t>(sizeof(DrawConstants)) + 255u) / 256u * 256u);
                            const Block lights = light_block(draw.lights);
                            if (!lights) {
                                skip(SkipReason::MeshUpload, d);
                                return;
                            }
                            if (lights.buffer != bound_lights.buffer || lights.offset != bound_lights.offset ||
                                bound_lights_generation != constants_.generation()) {
                                const UINT first = lights.offset / 16u;
                                cl->VSSetConstantBuffers1(1, 1, &lights.buffer, &first, &light_constants);
                                cl->PSSetConstantBuffers1(1, 1, &lights.buffer, &first, &light_constants);
                                bound_lights = lights;
                                bound_lights_generation = constants_.generation();
                            }
                            if (!bind_block(2, &block_data, sizeof(block_data))) {
                                skip(SkipReason::MeshUpload, d);
                                return;
                            }
                            bind(pipeline);
                            texture0(srv, block_data.sampler);
                            cl->DrawIndexed(sub.index_count, sub.first_index, 0);
                            if (tiles_probe() == 3u)  // TEMPORARY probe: the driver's batch ends after every draw
                                cl->Flush();
                            ++draws;
                        };
                        bool plain = false;
                        const bool alpha_is_c0 = (!material.vertex_colours || mesh->opaque_colours) &&
                                                 (constants.texture == kNoShaderResource || texture->texture.opaque);
                        if (alpha_is_c0 && exact_alpha_enabled())
                            constants.flags |= kExactAlpha;
                        if (exact_opaque_enabled()) {
                            const bool alpha_one = alpha_is_c0 && exact_alpha_enabled() &&
                                                   (!material.modulate || material.colour.w == 1.0f);
                            plain = identity_always(base_recipe) || (alpha_one && identity_when_opaque(base_recipe));
                        }
                        const ExtraPass& extra = material.extra;
                        const TextureSlot* extra_texture = drawable_texture(extra.texture);
                        if (extra.kind == ExtraPass::Kind::BumpEnvironment && extra_texture != nullptr) {
                            const std::uint32_t environment_sampler =
                                sampler_index(extra.sampler.filter, extra.sampler.u, extra.sampler.v);
                            fill_bump_environment(extra, kBound, environment_sampler, &constants);
                            bind_ps_texture(1, extra_texture->texture.srv.Get(), sampler(environment_sampler));
                        }
                        issue(Program::Base, base_recipe, constants,
                              texture != nullptr ? texture->texture.srv.Get() : nullptr, plain);
                        constants.flags &= ~(kOpaqueCheck | 256u | 512u | kExactAlpha);
                        if ((extra.kind == ExtraPass::Kind::Environment || extra.kind == ExtraPass::Kind::Dual) &&
                            extra_texture != nullptr) {
                            Recipe recipe = base_recipe;
                            recipe.depth_write = false;
                            DrawConstants second = constants;
                            second.texture = kBound;
                            second.sampler = sampler_index(extra.sampler.filter, extra.sampler.u, extra.sampler.v);
                            if (extra.kind == ExtraPass::Kind::Environment) {
                                recipe.src = Blend::One;
                                recipe.dst = Blend::One;
                                second.coefficient = extra.coefficient;
                                second.fog_enabled = fog_word(draw.recipe, recipe.dst);  // additive: toward black (Far World / E5)
                                second.cutoff = -1.0f;
                                issue(Program::Environment, recipe, second, extra_texture->texture.srv.Get());
                            } else {
                                recipe.src = extra.src;
                                recipe.dst = extra.dst;
                                second.fog_enabled = fog_word(draw.recipe, recipe.dst);
                                second.flags = (constants.flags & ~kSkipClear) | skip_clear_flag(recipe);
                                second.uv_set = extra.second_uv_set ? 1u : 0u;
                                for (int row = 0; row < 2; ++row)
                                    for (int col = 0; col < 3; ++col)
                                        second.uv_row[row][col] = extra.uv_transform[row][col];
                                second.cutoff = extra.alpha_cutoff > 0.0f ? extra.alpha_cutoff : -1.0f;
                                issue(Program::Dual, recipe, second, extra_texture->texture.srv.Get());
                            }
                        }
                    }
                    if (tiles) {
                        // The marks' UAV goes before a later pass reads them.
                        cl->OMSetRenderTargets(0, nullptr, nullptr);
                    }
                });
        };
        auto add_scene_pass = [&](const PassRecord* pass) {
            add_draw_pass(pass, "scene", t.colour, colour, first && !colour_ready ? Load::Clear : Load::Keep, false);
        };

        // The glare (shaders/glare.hlsl), as D3D12.
        TextureDesc sources_desc = colour;
        sources_desc.format = DXGI_FORMAT_R8G8B8A8_UNORM;
        sources_desc.clear_color = {0.0f, 0.0f, 0.0f, 0.0f};
        const auto even = [](double x) { return static_cast<std::uint32_t>(std::max(2L, 2L * std::lround(x / 2.0))); };
        TextureDesc level_a;
        level_a.width = even(96.0 * width / height);
        level_a.height = 128;
        level_a.format = DXGI_FORMAT_R8G8B8A8_UNORM;
        TextureDesc level_b = level_a;
        level_b.width = level_a.width / 2;
        level_b.height = level_a.height / 2;
        // One screen step: `screen` writes `out` from `inputs` (bound at t0, t1, ...) with root constants `fill_root`.
        auto add_screen_pass = [&](const char* name, Screen screen, const TextureDesc& out_desc,
                                   std::initializer_list<ResourceId> inputs, std::uint32_t sampler_slot,
                                   auto fill_root) {
            const ResourceId out = graph.create_texture(name, out_desc);
            const std::vector<ResourceId> reads(inputs);
            graph.add_pass(
                name,
                [&](d3d11::PassBuilder& p) {
                    for (const ResourceId input : reads)
                        p.read(input, Access::ShaderRead);
                    p.write(out, Access::RenderTarget, Load::Discard);
                },
                [this, screen, out, reads, fill_root, sampler_slot](d3d11::PassContext& c) {
                    ID3D11DeviceContext1* cl = c.context();
                    ID3D11RenderTargetView* rtv = c.rtv(out);
                    cl->OMSetRenderTargets(1, &rtv, nullptr);
                    c.full_viewport(out);
                    bind_screen(screen, false);
                    std::uint32_t root[16] = {};
                    fill_root(root);
                    set_root(root, false);
                    for (std::size_t i = 0; i < reads.size(); ++i) {
                        ID3D11ShaderResourceView* srv = c.srv(reads[i]);
                        cl->PSSetShaderResources(static_cast<UINT>(i), 1, &srv);
                    }
                    if (sampler_slot != ~0u) {
                        ID3D11SamplerState* filter = sampler(sampler_slot);
                        cl->PSSetSamplers(0, 1, &filter);
                    }
                    cl->Draw(3, 0);
                });
            return out;
        };
        auto capture_level = [&](ResourceId source, const TextureDesc& level, float gain) {
            const std::uint32_t s0 = width, s1 = height, s2 = level.width, s3 = level.height;
            const std::uint32_t gain_bits = float_bits(gain);
            return add_screen_pass("glare capture", Screen::GlareCapture, level, {source}, ~0u,
                                   [s0, s1, s2, s3, gain_bits](std::uint32_t* r) {
                                       r[0] = kBound;
                                       r[4] = s0;
                                       r[5] = s1;
                                       r[6] = s2;
                                       r[7] = s3;
                                       r[8] = gain_bits;
                                   });
        };
        auto capture_level_compute = [&](ResourceId resolved_sources, const TextureDesc& level, float gain,
                                         ResourceId tiles) {
            TextureDesc partial_desc;
            partial_desc.width = level.width;
            partial_desc.height = height;
            partial_desc.format = DXGI_FORMAT_R32G32B32A32_UINT;
            partial_desc.unordered_access = true;
            const ResourceId partial = graph.create_texture("glare row sums", partial_desc);
            TextureDesc level_desc = level;
            level_desc.unordered_access = true;
            const ResourceId out = graph.create_texture("glare capture", level_desc);
            const std::uint32_t w = width, h = height, lw = level.width, lh = level.height;
            const std::uint32_t gain_bits = float_bits(gain);
            const std::uint32_t per_group = std::max(1u, 254u * lw / w);
            graph.add_pass(
                "glare rows",
                [&](d3d11::PassBuilder& p) {
                    p.read(resolved_sources, Access::ShaderRead);
                    if (tiles != kNoResource)
                        p.read(tiles, Access::ShaderRead);
                    p.write(partial, Access::UnorderedAccess, Load::Discard);
                },
                [this, resolved_sources, tiles, partial, w, h, lw, lh, per_group](d3d11::PassContext& c) {
                    ID3D11DeviceContext1* cl = c.context();
                    cl->CSSetShader(cs_glare_rows_.Get(), nullptr, 0);
                    std::uint32_t root[16] = {};
                    root[0] = kBound;
                    root[1] = tiles != kNoResource ? kBound : kNoShaderResource;
                    root[2] = kBound;
                    root[4] = w;
                    root[5] = h;
                    root[6] = lw;
                    root[7] = lh;
                    root[8] = per_group;
                    set_root(root, true);
                    ID3D11ShaderResourceView* source = c.srv(resolved_sources);
                    cl->CSSetShaderResources(0, 1, &source);
                    if (tiles != kNoResource) {
                        ID3D11ShaderResourceView* marks = c.srv(tiles);
                        cl->CSSetShaderResources(4, 1, &marks);
                    }
                    ID3D11UnorderedAccessView* uav = c.uav(partial);
                    cl->CSSetUnorderedAccessViews(0, 1, &uav, nullptr);
                    cl->Dispatch((lw + per_group - 1) / per_group, (h + 15) / 16, 1);
                });
            graph.add_pass(
                "glare columns",
                [&](d3d11::PassBuilder& p) {
                    p.read(partial, Access::ShaderRead);
                    p.write(out, Access::UnorderedAccess, Load::Discard);
                },
                [this, partial, out, w, h, lw, lh, gain_bits](d3d11::PassContext& c) {
                    ID3D11DeviceContext1* cl = c.context();
                    cl->CSSetShader(cs_glare_columns_.Get(), nullptr, 0);
                    std::uint32_t root[16] = {};
                    root[0] = kBound;
                    root[1] = kBound;
                    root[4] = w;
                    root[5] = h;
                    root[6] = lw;
                    root[7] = lh;
                    root[8] = gain_bits;
                    set_root(root, true);
                    ID3D11ShaderResourceView* sums = c.srv(partial);
                    cl->CSSetShaderResources(5, 1, &sums);
                    ID3D11UnorderedAccessView* uav = c.uav(out);
                    cl->CSSetUnorderedAccessViews(1, 1, &uav, nullptr);
                    cl->Dispatch((lw + 7) / 8, (lh + 7) / 8, 1);
                });
            return out;
        };
        auto blur = [&](ResourceId level_id, const TextureDesc& level, std::uint32_t taps, float spread,
                        std::uint32_t axis) {
            if (taps == 0)
                return level_id;
            const std::uint32_t level_width = level.width, level_height = level.height;
            const std::uint32_t spread_bits = float_bits(spread);
            return add_screen_pass(axis == 0 ? "glare blur x" : "glare blur y", Screen::GlareBlur, level, {level_id},
                                   ~0u, [level_width, level_height, taps, spread_bits, axis](std::uint32_t* r) {
                                       r[0] = kBound;
                                       r[4] = level_width;
                                       r[5] = level_height;
                                       r[8] = taps;
                                       r[9] = spread_bits;
                                       r[10] = axis;
                                   });
        };
        struct FoldedGlare {
            ResourceId sources = kNoResource, first = kNoResource, second = kNoResource;
            bool active = false;
            std::vector<D3D11_RECT> spans;
        } folded;
        auto later_canvas_spans = [&](std::size_t glare_pass, std::vector<D3D11_RECT>* spans) {
            constexpr std::uint32_t kTile = 16;
            const std::uint32_t tiles_x = (width + kTile - 1) / kTile, tiles_y = (height + kTile - 1) / kTile;
            std::vector<std::uint8_t> marked(std::size_t{tiles_x} * tiles_y, 0);
            for (std::size_t q = glare_pass + 1; q < packet.passes.size(); ++q) {
                const PassRecord& later = packet.passes[q];
                if (later.view != v)
                    continue;
                if (later.kind != PassKind::Scene)
                    return false;
                for (std::uint32_t d = later.first_draw; d < later.first_draw + later.draw_count; ++d) {
                    if (d >= packet.draws.size())
                        return false;
                    const DrawRecord& draw = packet.draws[d];
                    if (draw.immediate >= packet.immediates.size())
                        return false;
                    const ImmediateDraw& im = packet.immediates[draw.immediate];
                    if (im.space != Space::Canvas ||
                        std::size_t{im.first_vertex} + im.vertex_count > packet.immediate_vertices.size())
                        return false;
                    Mat4 placement;
                    PixelBox unused;
                    if (im.region != kNoRegion && im.region < packet.canvas_regions.size())
                        region_projection(view.canvas, packet.canvas_regions[im.region], im.anchor,
                                          static_cast<float>(width), static_cast<float>(height), &placement, &unused);
                    else
                        placement = canvas_projection(view.canvas, im.anchor, static_cast<float>(width),
                                                      static_cast<float>(height));
                    const Mat4 m = multiply(placement, from3x4(draw.world));
                    double bx0 = 1e30, by0 = 1e30, bx1 = -1e30, by1 = -1e30;
                    for (std::uint32_t k = 0; k < im.vertex_count; ++k) {
                        const Float3& p = packet.immediate_vertices[im.first_vertex + k].position;
                        double cc[4];
                        for (int r = 0; r < 4; ++r)
                            cc[r] = static_cast<double>(m.m[r][0]) * p.x + static_cast<double>(m.m[r][1]) * p.y +
                                    static_cast<double>(m.m[r][2]) * p.z + m.m[r][3];
                        if (!(cc[3] > 0.0) || !std::isfinite(cc[0]) || !std::isfinite(cc[1]))
                            return false;
                        const double px = (cc[0] / cc[3] + 1.0) * 0.5 * width;
                        const double py = (1.0 - cc[1] / cc[3]) * 0.5 * height;
                        bx0 = std::min(bx0, px);
                        bx1 = std::max(bx1, px);
                        by0 = std::min(by0, py);
                        by1 = std::max(by1, py);
                    }
                    if (im.vertex_count == 0)
                        continue;
                    const auto clamp_x = [&](double value) { return std::clamp(value, -2.0, static_cast<double>(width) + 2.0); };
                    const auto clamp_y = [&](double value) { return std::clamp(value, -2.0, static_cast<double>(height) + 2.0); };
                    const long left = std::max(0L, static_cast<long>(std::floor(clamp_x(bx0))) - 1);
                    const long top = std::max(0L, static_cast<long>(std::floor(clamp_y(by0))) - 1);
                    const long right = std::min(static_cast<long>(width), static_cast<long>(std::ceil(clamp_x(bx1))) + 1);
                    const long bottom = std::min(static_cast<long>(height), static_cast<long>(std::ceil(clamp_y(by1))) + 1);
                    if (left >= right || top >= bottom)
                        continue;
                    for (long ty = top / kTile; ty <= (bottom - 1) / static_cast<long>(kTile); ++ty)
                        for (long tx = left / kTile; tx <= (right - 1) / static_cast<long>(kTile); ++tx)
                            marked[static_cast<std::size_t>(ty) * tiles_x + static_cast<std::size_t>(tx)] = 1;
                }
            }
            for (std::uint32_t ty = 0; ty < tiles_y; ++ty)
                for (std::uint32_t tx = 0; tx < tiles_x;) {
                    if (marked[std::size_t{ty} * tiles_x + tx] == 0) {
                        ++tx;
                        continue;
                    }
                    std::uint32_t end = tx;
                    while (end < tiles_x && marked[std::size_t{ty} * tiles_x + end] != 0)
                        ++end;
                    spans->push_back(D3D11_RECT{static_cast<LONG>(tx * kTile), static_cast<LONG>(ty * kTile),
                                                static_cast<LONG>(std::min(end * kTile, width)),
                                                static_cast<LONG>(std::min((ty + 1) * kTile, height))});
                    tx = end;
                }
            return true;
        };
        const std::uint32_t tile_columns = (width + 15) / 16, tile_rows = (height + 15) / 16;
        auto add_tiles_clear = [&]() {
            TextureDesc tiles_desc;
            tiles_desc.width = tile_columns;
            tiles_desc.height = tile_rows;
            tiles_desc.format = DXGI_FORMAT_R32_UINT;
            tiles_desc.unordered_access = true;
            const ResourceId tiles = graph.create_texture("glare tiles", tiles_desc);
            graph.add_pass(
                "glare tiles clear", [&](d3d11::PassBuilder& p) { p.write(tiles, Access::UnorderedAccess, Load::Discard); },
                [this, tiles, tile_columns, tile_rows](d3d11::PassContext& c) {
                    ID3D11DeviceContext1* cl = c.context();
                    cl->CSSetShader(cs_glare_tiles_clear_.Get(), nullptr, 0);
                    std::uint32_t root[16] = {};
                    root[0] = kBound;
                    root[1] = tile_columns;
                    root[2] = tile_rows;
                    set_root(root, true);
                    ID3D11UnorderedAccessView* uav = c.uav(tiles);
                    if (tiles_probe() == 1u) {  // TEMPORARY probe: every tile marked
                        const UINT ones[4] = {1u, 1u, 1u, 1u};
                        cl->ClearUnorderedAccessViewUint(uav, ones);
                        return;
                    }
                    cl->CSSetUnorderedAccessViews(2, 1, &uav, nullptr);
                    cl->Dispatch((tile_columns + 7) / 8, (tile_rows + 7) / 8, 1);
                });
            return tiles;
        };
        auto add_tile_resolve = [&](ResourceId from, const TextureDesc& from_desc, ResourceId tiles, ResourceId into) {
            const std::uint32_t samples = from_desc.samples, w = width, h = height;
            graph.add_pass(
                "glare resolve",
                [&](d3d11::PassBuilder& p) {
                    p.read(from, Access::ShaderRead);
                    p.read(tiles, Access::ShaderRead);
                    p.write(into, Access::RenderTarget, Load::Clear);
                },
                [this, from, tiles, into, samples, w, h, tile_columns, tile_rows](d3d11::PassContext& c) {
                    ID3D11DeviceContext1* cl = c.context();
                    ID3D11RenderTargetView* rtv = c.rtv(into);
                    cl->OMSetRenderTargets(1, &rtv, nullptr);
                    c.full_viewport(into);
                    bind_screen(Screen::ResolveTiles, false);
                    std::uint32_t root[16] = {};
                    root[0] = kBound;
                    root[1] = tile_columns;
                    root[2] = w;
                    root[3] = h;
                    root[4] = kBound;
                    root[5] = samples;
                    set_root(root, false);
                    ID3D11ShaderResourceView* marks = c.srv(tiles);
                    cl->VSSetShaderResources(4, 1, &marks);
                    ID3D11ShaderResourceView* source = c.srv(from);
                    cl->PSSetShaderResources(3, 1, &source);
                    cl->DrawInstanced(6, tile_columns * tile_rows, 0, 0);
                });
        };
        auto add_glare = [&](const GlareParams& g, ResourceId sources_ms, std::size_t glare_pass, ResourceId tiles) {
            TextureDesc single = sources_desc;
            single.samples = 1;
            const ResourceId sources = graph.create_texture("glare sources resolved", single);
            if (tiles != kNoResource)
                add_tile_resolve(sources_ms, sources_desc, tiles, sources);
            else
                add_resolve("glare resolve", sources_ms, sources_desc, sources);
            const bool compute_capture_fits =
                width <= 254u * level_a.width && std::uint64_t{width} * height * 255u < (std::uint64_t{1} << 32);
            const bool compute = compute_capture_fits && glare_compute();
            ResourceId a = kNoResource, b = kNoResource;
            if (g.level_a) {
                a = compute ? capture_level_compute(sources, level_a, g.gain_a, tiles)
                            : capture_level(sources, level_a, g.gain_a);
                a = blur(a, level_a, g.taps_a[0], g.spread_a, 0);
                a = blur(a, level_a, g.taps_a[1], g.spread_a, 1);
            }
            if (g.level_b) {
                if (a != kNoResource && !g.b_from_sources) {
                    const std::uint32_t a_width = level_a.width, a_height = level_a.height;
                    const std::uint32_t gain_bits = float_bits(g.gain_b);
                    b = add_screen_pass("glare box", Screen::GlareBox, level_b, {a}, ~0u,
                                        [a_width, a_height, gain_bits](std::uint32_t* r) {
                                            r[0] = kBound;
                                            r[4] = a_width;
                                            r[5] = a_height;
                                            r[8] = gain_bits;
                                        });
                } else {
                    b = capture_level(sources, level_b, g.gain_b);
                }
                b = blur(b, level_b, g.taps_b[0], g.spread_b, 0);
                b = blur(b, level_b, g.taps_b[1], g.spread_b, 1);
            }
            ResourceId first_level = a, second_level = b;
            if (a != kNoResource && b != kNoResource && !g.separate) {
                const std::uint32_t a_width = level_a.width, a_height = level_a.height;
                first_level = add_screen_pass("glare merge", Screen::GlareMerge, level_a, {a, b}, linear_clamp,
                                              [a_width, a_height, linear_clamp](std::uint32_t* r) {
                                                  r[0] = kBound;
                                                  r[1] = kBound;
                                                  r[2] = linear_clamp;
                                                  r[4] = a_width;
                                                  r[5] = a_height;
                                              });
                second_level = kNoResource;
            } else if (a == kNoResource) {
                first_level = b;
                second_level = kNoResource;
            }
            std::vector<D3D11_RECT> spans;
            const bool fold = colour.samples >= 4 && !folded.active && options_.debug_glare_parts == 0u &&
                              !options_.debug_glare_only && fold_glare_composite() &&
                              later_canvas_spans(glare_pass, &spans);
            if (fold) {
                folded = FoldedGlare{sources, first_level, second_level, true, spans};
                ++render_stats_.glare_composites_folded;
                render_stats_.folded_glare_spans += spans.size();
                if (spans.empty()) {
                    ++glares;
                    return;
                }
            }
            graph.add_pass(
                "glare composite",
                [&](d3d11::PassBuilder& p) {
                    p.read(sources, Access::ShaderRead);
                    if (first_level != kNoResource)
                        p.read(first_level, Access::ShaderRead);
                    if (second_level != kNoResource)
                        p.read(second_level, Access::ShaderRead);
                    p.write(t.colour, Access::RenderTarget, Load::Keep);
                },
                [this, &t, sources, first_level, second_level, linear_clamp, width, height, fold, spans,
                 glare_parts = options_.debug_glare_parts](d3d11::PassContext& c) {
                    ID3D11DeviceContext1* cl = c.context();
                    ID3D11RenderTargetView* rtv = c.rtv(t.colour);
                    cl->OMSetRenderTargets(1, &rtv, nullptr);
                    c.full_viewport(t.colour);
                    bind_screen(Screen::GlareComposite, true);
                    std::uint32_t root[16] = {};
                    root[0] = kBound;
                    root[1] = first_level != kNoResource ? kBound : kNoShaderResource;
                    root[2] = second_level != kNoResource ? kBound : kNoShaderResource;
                    root[3] = linear_clamp;
                    root[4] = width;
                    root[5] = height;
                    if (glare_parts == 1u)
                        root[1] = root[2] = kNoShaderResource;
                    else if (glare_parts == 2u)
                        root[0] = kNoShaderResource;
                    set_root(root, false);
                    ID3D11ShaderResourceView* images[3] = {
                        c.srv(sources), first_level != kNoResource ? c.srv(first_level) : nullptr,
                        second_level != kNoResource ? c.srv(second_level) : nullptr};
                    cl->PSSetShaderResources(0, 3, images);
                    ID3D11SamplerState* filter = sampler(linear_clamp);
                    cl->PSSetSamplers(0, 1, &filter);
                    if (!fold) {
                        cl->Draw(3, 0);
                        return;
                    }
                    for (const D3D11_RECT& span : spans) {
                        cl->RSSetScissorRects(1, &span);
                        cl->Draw(3, 0);
                    }
                });
            ++glares;
        };

        ResourceId glare_sources = kNoResource;
        ResourceId glare_source_tiles = kNoResource;
        ResourceId snapshot_texture = kNoResource;
        for (const PassRecord& pass : packet.passes) {
            if (pass.view != v)
                continue;
            switch (pass.kind) {
            case PassKind::Scene:
                add_scene_pass(&pass);
                break;
            case PassKind::GlareSources: {
                if (first)
                    add_scene_pass(nullptr);
                const bool fresh = glare_sources == kNoResource;
                if (fresh) {
                    glare_sources = graph.create_texture("glare sources", sources_desc);
                    if (sources_desc.samples > 1 && glare_tiles())
                        glare_source_tiles = add_tiles_clear();
                }
                add_draw_pass(&pass, "glare sources", glare_sources, sources_desc, fresh ? Load::Clear : Load::Keep,
                              true, glare_source_tiles);
                break;
            }
            case PassKind::Glare:
                if (glare_sources != kNoResource) {
                    // TEMPORARY probe (dx11-parity): 2 = the marks are written but not used (whole resolve / capture).
                    add_glare(pass.glare, glare_sources, static_cast<std::size_t>(&pass - packet.passes.data()),
                              tiles_probe() == 2u ? kNoResource : glare_source_tiles);
                    glare_sources = kNoResource;
                    glare_source_tiles = kNoResource;
                }
                break;
            case PassKind::Snapshot:
            case PassKind::SaveHistory: {
                const bool save = pass.kind == PassKind::SaveHistory;
                const SnapshotId id = pass_snapshot[static_cast<std::size_t>(&pass - packet.passes.data())];
                if (save ? history_ids[v] == kNoResource : id >= snapshot_ids.size())
                    break;
                if (first)
                    add_scene_pass(nullptr);
                ResourceId resolved_id = kNoResource;
                if (save) {
                    resolved_id = commit_history ? history_ids[v] : graph.create_texture("history resolve", resolved);
                } else {
                    if (snapshot_texture == kNoResource)
                        snapshot_texture = graph.create_texture("scene snapshot", resolved);
                    resolved_id = snapshot_texture;
                }
                TexelRect region;
                const bool part = !save && snapshot_whole[id] == 0u;
                if (part && snapshot_region[id].empty())
                    region = TexelRect{0, 0, 1, 1};
                else if (part)
                    region = snapshot_region[id];
                add_resolve(save ? "history resolve" : "snapshot", t.colour, colour, resolved_id, part ? &region : nullptr);
                if (save && !commit_history) {
                    history_ids[v] = resolved_id;
                    history_valid = true;
                    break;
                }
                if (save) {
                    history_valid = true;
                    history_saved[v] = 1;
                } else {
                    snapshot_ids[id] = resolved_id;
                    snapshot_order[id] = ++snapshot_fills;
                    ++snapshots;
                }
                break;
            }
            }
        }
        if (first)
            add_scene_pass(nullptr);
        const bool fold = fold_into[v] != SIZE_MAX;
        if (fold)
            views[fold_into[v]].colour = graph.create_texture("view colour", colour);
        else
            t.resolved = graph.create_texture("view", resolved);
        const ResourceId resolve_into = fold ? views[fold_into[v]].colour : t.resolved;
        if (folded.active) {
            const ResourceId from = t.colour, into = resolve_into;
            const FoldedGlare g = folded;
            const std::uint32_t samples = colour.samples;
            graph.add_pass(
                "resolve",
                [&](d3d11::PassBuilder& p) {
                    p.read(from, Access::ShaderRead);
                    p.read(g.sources, Access::ShaderRead);
                    if (g.first != kNoResource)
                        p.read(g.first, Access::ShaderRead);
                    if (g.second != kNoResource)
                        p.read(g.second, Access::ShaderRead);
                    p.write(into, Access::RenderTarget, Load::Discard);
                },
                [this, from, into, g, samples, linear_clamp, width, height](d3d11::PassContext& c) {
                    ID3D11DeviceContext1* cl = c.context();
                    ID3D11RenderTargetView* rtv = c.rtv(into);
                    cl->OMSetRenderTargets(1, &rtv, nullptr);
                    c.full_viewport(into);
                    bind_screen(Screen::ResolveGlare, false);
                    std::uint32_t root[16] = {};
                    root[0] = kBound;
                    root[1] = g.first != kNoResource ? kBound : kNoShaderResource;
                    root[2] = g.second != kNoResource ? kBound : kNoShaderResource;
                    root[3] = linear_clamp;
                    root[4] = kBound;
                    root[5] = samples;
                    root[8] = width;
                    root[9] = height;
                    root[12] = resolve_low_byte();  // root3.x: diagnostics only
                    set_root(root, false);
                    ID3D11ShaderResourceView* images[4] = {c.srv(g.sources),
                                                           g.first != kNoResource ? c.srv(g.first) : nullptr,
                                                           g.second != kNoResource ? c.srv(g.second) : nullptr,
                                                           c.srv(from)};
                    cl->PSSetShaderResources(0, 4, images);
                    ID3D11SamplerState* filter = sampler(linear_clamp);
                    cl->PSSetSamplers(0, 1, &filter);
                    cl->Draw(3, 0);
                    // The spans got the composite before the draws after it: their samples are resolved as they are.
                    cl->PSSetShader(ps_resolve_.Get(), nullptr, 0);
                    for (const D3D11_RECT& span : g.spans) {
                        cl->RSSetScissorRects(1, &span);
                        cl->Draw(3, 0);
                    }
                });
        } else {
            add_resolve("resolve", t.colour, colour, resolve_into);
        }
    }

    graph.add_pass(
        "compose",
        [&](d3d11::PassBuilder& p) {
            for (const ViewTargets& t : views)
                if (t.resolved != kNoResource)
                    p.read(t.resolved, Access::ShaderRead);
            bool covered = false;
            for (const ViewTargets& t : views)
                covered = covered || (t.resolved != kNoResource && t.scissor.left <= 0 && t.scissor.top <= 0 &&
                                      t.scissor.right >= static_cast<LONG>(output.width) &&
                                      t.scissor.bottom >= static_cast<LONG>(output.height));
            p.write(out_id, Access::RenderTarget, covered ? Load::Discard : Load::Clear);
        },
        [this, &views, out_id, point_clamp](d3d11::PassContext& c) {
            ID3D11DeviceContext1* cl = c.context();
            ID3D11RenderTargetView* rtv = c.rtv(out_id);
            cl->OMSetRenderTargets(1, &rtv, nullptr);
            bind_screen(Screen::Under, false);
            ID3D11SamplerState* filter = sampler(point_clamp);
            cl->PSSetSamplers(0, 1, &filter);
            for (const ViewTargets& t : views) {
                if (t.resolved == kNoResource)
                    continue;
                c.set_viewport(t.viewport, t.scissor);
                std::uint32_t root[16] = {};
                root[4] = kBound;
                root[5] = point_clamp;
                set_root(root, false);
                ID3D11ShaderResourceView* srv = c.srv(t.resolved);
                cl->PSSetShaderResources(0, 1, &srv);
                cl->Draw(3, 0);
            }
        });
    if (scaled) {
        const double picture_aspect = output.picture_aspect;
        const gekko::PixelSize place = gekko::fit_aspect(
            {output.present_width, output.present_height},
            picture_aspect > 0.0 ? picture_aspect : static_cast<double>(output.width) / output.height);
        const float vw = static_cast<float>(place.width), vh = static_cast<float>(place.height);
        const D3D11_VIEWPORT viewport{static_cast<float>((output.present_width - place.width) / 2u),
                                      static_cast<float>((output.present_height - place.height) / 2u), vw, vh, 0.0f,
                                      1.0f};
        const D3D11_RECT scissor{static_cast<LONG>(viewport.TopLeftX), static_cast<LONG>(viewport.TopLeftY),
                                 static_cast<LONG>(viewport.TopLeftX + vw), static_cast<LONG>(viewport.TopLeftY + vh)};
        const bool box = output.width == 2u * place.width && output.height == 2u * place.height;
        const std::uint32_t source_w = output.width, source_h = output.height;
        graph.add_pass(
            "present scale",
            [&](d3d11::PassBuilder& p) {
                p.read(out_id, Access::ShaderRead);
                p.write(present_id, Access::RenderTarget, Load::Clear);
            },
            [this, out_id, present_id, viewport, scissor, box, source_w, source_h](d3d11::PassContext& c) {
                ID3D11DeviceContext1* cl = c.context();
                ID3D11RenderTargetView* rtv = c.rtv(present_id);
                cl->OMSetRenderTargets(1, &rtv, nullptr);
                bind_screen(Screen::Scale, false);
                c.set_viewport(viewport, scissor);
                std::uint32_t root[16] = {};
                root[4] = kBound;
                root[5] = box ? 1u : 0u;
                root[8] = source_w;
                root[9] = source_h;
                set_root(root, false);
                ID3D11ShaderResourceView* srv = c.srv(out_id);
                cl->PSSetShaderResources(0, 1, &srv);
                cl->Draw(3, 0);
            });
    }
    if (hud_overlay && scaled) {
        struct HudView {
            std::size_t view;
            D3D11_VIEWPORT viewport;
            D3D11_RECT rect;
        };
        std::vector<HudView> hud_views;
        const double sx = static_cast<double>(hud_place.width) / output.width;
        const double sy = static_cast<double>(hud_place.height) / output.height;
        const double ox = static_cast<double>((output.present_width - hud_place.width) / 2u);
        const double oy = static_cast<double>((output.present_height - hud_place.height) / 2u);
        for (std::size_t v = 0; v < packet.views.size(); ++v) {
            bool any = false;
            for (const PassRecord& pass : packet.passes)
                for (std::uint32_t d = pass.first_draw;
                     pass.view == v && !any && d < pass.first_draw + pass.draw_count && d < hud_deferred.size(); ++d)
                    any = hud_deferred[d] != 0u;
            if (!any)
                continue;
            const ViewRecord& view = packet.views[v];
            const double x0 = box_x + std::round(view.rect.x * box_w), y0 = box_y + std::round(view.rect.y * box_h);
            const double x1 = box_x + std::round((view.rect.x + view.rect.width) * box_w);
            const double y1 = box_y + std::round((view.rect.y + view.rect.height) * box_h);
            const LONG l = static_cast<LONG>(std::lround(ox + x0 * sx)), tp = static_cast<LONG>(std::lround(oy + y0 * sy));
            const LONG r = static_cast<LONG>(std::lround(ox + x1 * sx)), b = static_cast<LONG>(std::lround(oy + y1 * sy));
            if (r <= l || b <= tp)
                continue;
            hud_views.push_back({v,
                                 D3D11_VIEWPORT{static_cast<float>(l), static_cast<float>(tp), static_cast<float>(r - l),
                                                static_cast<float>(b - tp), 0.0f, 1.0f},
                                 D3D11_RECT{l, tp, r, b}});
        }
        graph.add_pass(
            "hud overlay", [&](d3d11::PassBuilder& p) { p.write(present_id, Access::RenderTarget, Load::Keep); },
            [this, &packet, &hud_deferred, hud_views, present_id, &bind_block](d3d11::PassContext& c) {
                ID3D11DeviceContext1* cl = c.context();
                ID3D11RenderTargetView* rtv = c.rtv(present_id);
                cl->OMSetRenderTargets(1, &rtv, nullptr);
                bound_pipeline_ = nullptr;
                for (const HudView& hv : hud_views) {
                    const ViewRecord& view = packet.views[hv.view];
                    const float w = hv.viewport.Width, h = hv.viewport.Height;
                    std::array<Mat4, kAnchorCount> placement;
                    std::array<D3D11_RECT, kAnchorCount> scissor;
                    for (std::size_t a = 0; a < placement.size(); ++a) {
                        placement[a] = canvas_projection(view.canvas, static_cast<Anchor>(a), w, h);
                        const D3D11_RECT local = to_rect(
                            shadow::render::canvas_scissor(view.canvas, static_cast<Anchor>(a), placement[a], w, h));
                        scissor[a] = D3D11_RECT{std::max(hv.rect.left, hv.rect.left + local.left),
                                                std::max(hv.rect.top, hv.rect.top + local.top),
                                                std::min(hv.rect.right, hv.rect.left + local.right),
                                                std::min(hv.rect.bottom, hv.rect.top + local.bottom)};
                        if (scissor[a].right < scissor[a].left) scissor[a].right = scissor[a].left;
                        if (scissor[a].bottom < scissor[a].top) scissor[a].bottom = scissor[a].top;
                    }
                    c.set_viewport(hv.viewport, hv.rect);
                    for (const PassRecord& pass : packet.passes) {
                        if (pass.view != hv.view)
                            continue;
                        for (std::uint32_t d = pass.first_draw;
                             d < pass.first_draw + pass.draw_count && d < hud_deferred.size(); ++d) {
                            if (hud_deferred[d] == 0u)
                                continue;
                            const DrawRecord& draw = packet.draws[d];
                            const ImmediateDraw& im = packet.immediates[draw.immediate];
                            const bool lines = im.topology == Topology::Lines || im.topology == Topology::LineStrip;
                            const Pipeline* pipeline =
                                mesh_pipeline(Program::Immediate, draw.recipe, 1u, lines, false, false, true);
                            if (pipeline == nullptr || im.vertex_count == 0 ||
                                std::size_t{im.first_vertex} + im.vertex_count > packet.immediate_vertices.size() ||
                                std::size_t{im.first_index} + im.index_count > packet.immediate_indices.size())
                                continue;
                            const TextureSlot* texture = drawable_texture(im.texture);
                            const auto vertex_bytes =
                                static_cast<std::uint32_t>(std::uint64_t{im.vertex_count} * sizeof(ImmediateVertex));
                            const auto index_bytes =
                                static_cast<std::uint32_t>(std::uint64_t{im.index_count} * sizeof(std::uint32_t));
                            vertices_.reserve(vertex_bytes + index_bytes + 64u);
                            const Block indices =
                                im.index_count != 0
                                    ? vertices_.write(cl, &packet.immediate_indices[im.first_index], index_bytes, 16)
                                    : Block{};
                            const Block vertices =
                                vertices_.write(cl, &packet.immediate_vertices[im.first_vertex], vertex_bytes, 16);
                            if (!vertices || (im.index_count != 0 && (!indices || vertices.offset == 0u)))
                                continue;
                            Mat4 region_placement;
                            PixelBox region_box;
                            const bool in_region = im.region != kNoRegion && im.region < packet.canvas_regions.size();
                            if (in_region)
                                region_projection(view.canvas, packet.canvas_regions[im.region], im.anchor, w, h,
                                                  &region_placement, &region_box);
                            const Mat4& place =
                                in_region ? region_placement : placement[static_cast<std::size_t>(im.anchor)];
                            ImmediateConstants constants{};
                            store_column_major(multiply(place, from3x4(draw.world)), constants.world_view_projection);
                            constants.uv_row[0][0] = 1.0f;
                            constants.uv_row[1][1] = 1.0f;
                            constants.texture = texture != nullptr ? kBound : kNoShaderResource;
                            constants.sampler = sampler_index(im.sampler.filter, im.sampler.u, im.sampler.v);
                            constants.cutoff = draw.recipe.alpha_cutoff > 0.0f ? draw.recipe.alpha_cutoff : -1.0f;
                            constants.flags = skip_clear_flag(draw.recipe);
                            fill_fog(&constants, draw.recipe, draw.recipe.dst);  // incl. Far World void curve
                            if (!bind_block(2, &constants, sizeof(constants)))
                                continue;
                            bind(pipeline);
                            ID3D11ShaderResourceView* srv = texture != nullptr ? texture->texture.srv.Get() : nullptr;
                            cl->PSSetShaderResources(0, 1, &srv);
                            ID3D11SamplerState* filter = sampler(constants.sampler);
                            cl->PSSetSamplers(0, 1, &filter);
                            cl->IASetPrimitiveTopology(to_d3d11(im.topology));
                            const UINT stride = sizeof(ImmediateVertex), offset = vertices.offset;
                            cl->IASetVertexBuffers(0, 1, &vertices.buffer, &stride, &offset);
                            D3D11_RECT clip = scissor[static_cast<std::size_t>(im.anchor)];
                            if (in_region) {
                                const D3D11_RECT local = to_rect(region_box);
                                clip = D3D11_RECT{std::max(hv.rect.left, hv.rect.left + local.left),
                                                  std::max(hv.rect.top, hv.rect.top + local.top),
                                                  std::min(hv.rect.right, hv.rect.left + local.right),
                                                  std::min(hv.rect.bottom, hv.rect.top + local.bottom)};
                                if (clip.right < clip.left) clip.right = clip.left;
                                if (clip.bottom < clip.top) clip.bottom = clip.top;
                            }
                            cl->RSSetScissorRects(1, &clip);
                            if (im.index_count != 0) {
                                cl->IASetIndexBuffer(indices.buffer, DXGI_FORMAT_R32_UINT, indices.offset);
                                cl->DrawIndexed(im.index_count, 0, 0);
                            } else {
                                cl->Draw(im.vertex_count, 0);
                            }
                        }
                    }
                }
                cl->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            });
    }
    if (capture != nullptr) {
        const ResourceId captured = scaled ? present_id : out_id;
        graph.add_pass(
            "capture",
            [&](d3d11::PassBuilder& p) {
                p.read(captured, Access::CopySource);
                p.side_effect();
            },
            [capture, captured](d3d11::PassContext& c) { c.context()->CopyResource(capture, c.texture(captured)); });
    }
    if (!graph.compile(pool_, error))
        return false;
    graph.execute(cx);
    bound_pipeline_ = nullptr;
    std::uint64_t history_saves = 0;
    for (std::size_t v = 0; v < history_saved.size(); ++v) {
        if (history_saved[v] != 0u) {
            histories_[v].valid = true;
            ++history_saves;
        }
    }
    render_stats_.snapshots = snapshots;
    render_stats_.history_saves = history_saves;
    render_stats_.draws = draws;
    render_stats_.skipped_draws = skipped;
    render_stats_.skipped_draws_total += skipped;
    render_stats_.skin_jobs = static_cast<std::uint64_t>(
        std::count_if(skin_jobs.begin(), skin_jobs.end(), [](const SkinJob& job) { return job.skin; }));
    render_stats_.morph_jobs = morph_jobs;
    render_stats_.skinned_vertices = skinned_vertices;
    render_stats_.particle_batches = packet.particle_batches.size();
    render_stats_.particles = particles;
    render_stats_.glares = glares;
    render_stats_.immediates = immediates;
    ++render_stats_.frames;
    return true;
}

}  // namespace shadow::render
