#pragma once

// Render graph v0 (docs/plan/04-renderer.md §4.2): passes declare the resources they read and
// write; the graph orders them, allocates transient resources, derives every barrier and image
// layout transition, and records into a command list. Nothing in a pass body issues a barrier by
// hand, and nothing in the graph's API names the backend: resources, accesses, layouts and stages
// are the engine's own (rhi.h), and a pass body is handed a `CommandList` (commands.h).
//
// clang-format off
//     RenderGraph graph(device);
//     const RgBuffer temp = graph.create_buffer("temp", {bytes, BufferUsage::Storage});
//     const RgBuffer out = graph.import_buffer("out", out_resource);
//     graph.add_pass("fill", PassKind::Compute,
//         [&](PassBuilder& b) { b.write(temp, Access::ComputeWrite); },
//         [&](CommandList cmd, RenderGraph& g) { ...dispatch over g.buffer(temp)... });
//     graph.add_pass("scale", PassKind::Compute,
//         [&](PassBuilder& b) { b.read(temp, Access::ComputeRead); b.write(out, Access::ComputeWrite); },
//         [&](CommandList cmd, RenderGraph& g) { ... });
//     graph.compile(&error);
//     graph.execute(commands);
// clang-format on
//
// v0 executes passes in declaration order and validates that every read has a producer; it
// allocates one physical resource per transient (no aliasing yet) and keeps them until reset().
// Pass bodies are stored in an arena, so they must be trivially destructible: capture by
// reference or pointer, which matches per-frame lifetimes. Later: aliasing, async compute
// scheduling, raster passes through dynamic rendering, and a persistent graph cache.

#include <core/base/macros.h>
#include <core/base/types.h>
#include <core/containers/vector.h>
#include <core/memory/arena.h>
#include <domain/gfx/commands.h>
#include <domain/gfx/resources.h>
#include <domain/gfx/rhi.h>

#include <string>
#include <type_traits>
#include <utility>

namespace engine::gfx {

struct RgBuffer {
  u32 index = ~u32{0};
  bool valid() const noexcept { return index != ~u32{0}; }
};
struct RgImage {
  u32 index = ~u32{0};
  bool valid() const noexcept { return index != ~u32{0}; }
};

struct RgBufferDesc {
  u64 size = 0;
  BufferUsage usage = BufferUsage::None;
  bool host_visible = false;  // persistently mapped; for readback and upload
};

struct RgImageDesc {
  u32 width = 0;
  u32 height = 0;
  Format format = Format::Undefined;
  ImageUsage usage = ImageUsage::None;
};

enum class PassKind : u8 { Compute, Transfer, Raster };

// How a pass touches a resource. Each maps to a pipeline stage, a memory access, and (for images)
// the ImageLayout the pass needs; the graph derives barriers from the transitions between them.
enum class Access : u8 {
  ComputeRead,             // storage read in a compute shader (images: General)
  ComputeWrite,            // storage write in a compute shader (images: General)
  ComputeReadWrite,        // both
  SampledRead,             // sampled/texture read in any shader (images: ShaderReadOnly)
  TransferRead,            // copy source (images: TransferSrc)
  TransferWrite,           // copy or clear destination (images: TransferDst)
  ColorAttachment,         // written through dynamic rendering (images: ColorAttachment)
  DepthAttachment,         // depth/stencil attachment (images: DepthAttachment)
  IndirectRead,            // indirect draw or dispatch arguments (buffers)
  MeshRead,                // storage read in task or mesh shaders (buffers)
  FragmentRead,            // storage read in fragment shaders (buffers)
  FragmentReadWrite,       // storage read and write (atomics) in fragment shaders (buffers)
  VertexRead,              // storage read in vertex shaders (buffers)
  IndexRead,               // an index buffer read by an indexed draw (buffers)
  AccelerationBuildRead,   // acceleration structure build inputs: geometry, records, references
  AccelerationBuildWrite,  // what a build writes: the structure, addresses, sizes (buffers)
  RayQueryRead,            // an acceleration structure traversed by ray queries in compute
  FragmentRayQueryRead,    // the same, traversed from a fragment shader (the shadowed resolve)
};
bool access_writes(Access access) noexcept;

class RenderGraph;
class FrameContext;

class PassBuilder {
 public:
  void read(RgBuffer buffer, Access access);
  void write(RgBuffer buffer, Access access);
  void read(RgImage image, Access access);
  void write(RgImage image, Access access);
  // Raster passes only: the graph begins and ends dynamic rendering around the body with these
  // attachments, a full-extent viewport and scissor, and the declared load operation.
  void color_attachment(RgImage image, LoadOp load = LoadOp::Load, ClearColor clear = {});
  void depth_attachment(RgImage image, LoadOp load = LoadOp::Load, float clear_depth = 0.0f);
  // Raster passes without attachments (fragment shaders writing storage through atomics, as the
  // visibility buffer does) declare their render area here instead.
  void render_area(u32 width, u32 height);

 private:
  friend class RenderGraph;
  PassBuilder(RenderGraph& graph, u32 pass) noexcept : graph_(&graph), pass_(pass) {}
  RenderGraph* graph_;
  u32 pass_;
};

class RenderGraph {
 public:
  using ExecuteFn = void (*)(CommandList commands, RenderGraph& graph, void* context);

  explicit RenderGraph(const Device& device);
  ~RenderGraph();
  ENGINE_NON_COPYABLE(RenderGraph);

  // Releases every transient resource and every pass, ready for a new frame. **What the graph made
  // for the last execute() — its attachment views, and its transients by the same road (no caller
  // makes one yet, and only the views are held by a case) — is retired, not destroyed, when the
  // graph is told its frames** (`set_frames`; F34; gfx.md, "Frames"): one graph shared by the slots
  // of a FrameContext is reset while the frame before may still be executing, so they go to the
  // frame context's deferral and are destroyed when the slot comes round. Without it they are
  // destroyed at once, which is right only for a caller that waited for the last execute() (a
  // blocking submission, a test). Views an import was given are its owner's and are never touched.
  void reset() noexcept;
  // The frame context whose slots this graph's executions are recorded into; it outlives reset()
  // and must outlive the graph (the destructor's reset retires into it). Null: destroy at reset.
  void set_frames(FrameContext* frames) noexcept { frames_ = frames; }

  // --- resources ---
  RgBuffer create_buffer(const char* name, const RgBufferDesc& desc);
  RgImage create_image(const char* name, const RgImageDesc& desc);
  // Imported resources keep their identity across graphs; the graph is told how the resource
  // was last used so its first barrier is correct, and reports the final state afterwards.
  RgBuffer import_buffer(const char* name, const BufferResource& buffer,
                         PipelineStage last_stage = PipelineStage::None,
                         MemoryAccess last_access = MemoryAccess::None);
  RgImage import_image(const char* name, const ImageResource& image,
                       ImageLayout current_layout = ImageLayout::Undefined,
                       PipelineStage last_stage = PipelineStage::None,
                       MemoryAccess last_access = MemoryAccess::None);
  // The same with a whole-image view its owner keeps (a swapchain's, a renderer's target's), which
  // an attachment then uses instead of a view the graph makes: a steady frame makes no view (F34).
  RgImage import_image(const char* name, const ImageResource& image, ImageViewHandle view,
                       ImageLayout current_layout = ImageLayout::Undefined,
                       PipelineStage last_stage = PipelineStage::None,
                       MemoryAccess last_access = MemoryAccess::None);
  // Layout an image must be in after execute(), such as ImageLayout::Present for a swapchain
  // image; the graph appends the transition after the last pass when needed.
  void set_final_layout(RgImage image, ImageLayout layout);

  // --- passes ---
  // `setup` runs now with a PassBuilder; `execute` runs during execute(). Both must be trivially
  // destructible (capture by reference or pointer).
  template <class Setup, class Execute>
  void add_pass(const char* name, PassKind kind, Setup&& setup, Execute&& execute) {
    using E = std::decay_t<Execute>;
    static_assert(std::is_trivially_destructible_v<E>,
                  "render graph pass bodies must capture by reference or pointer");
    E* stored = arena_.create<E>(std::forward<Execute>(execute));
    const u32 pass = add_pass_raw(
        name, kind,
        [](CommandList commands, RenderGraph& graph, void* context) {
          (*static_cast<E*>(context))(commands, graph);
        },
        stored);
    PassBuilder builder(*this, pass);
    setup(builder);
  }
  u32 add_pass_raw(const char* name, PassKind kind, ExecuteFn body, void* context);

  // --- compile and execute ---
  // Validates (every read has a prior writer or is imported; declared resources exist),
  // allocates transients, and computes barriers. False with `error` on a problem.
  bool compile(std::string* error = nullptr);
  bool compiled() const noexcept { return compiled_; }
  // Records barriers and pass bodies into `commands`, in order.
  void execute(CommandList commands);
  // **The serialized frame** (the pass audit's guard check 3, R186): with it on, execute() also
  // records before every pass one global barrier from every stage and access to every stage and
  // access, so nothing runs beside anything. A picture that differs with it on and off has a
  // dependency nobody declared. Off by default; it outlives reset(), and moves no barrier count.
  void set_serialize(bool on) noexcept { serialize_ = on; }
  bool serialize() const noexcept { return serialize_; }
  // **Pass labels** (R219): with it on, execute() wraps every pass — its barriers, its rendering
  // scope and its body — in a command-buffer label named as the pass is, so a Vulkan capture
  // (Nsight Systems' Vulkan trace, RenderDoc) shows the frame by the graph's passes. Only where the
  // device enabled VK_EXT_debug_utils (`DeviceFeatures::debug_labels`); the caller passes both.
  // Off by default and then one test of a bool a pass; it outlives reset(), and moves no barrier.
  void set_labels(bool on) noexcept { labels_ = on; }
  bool labels() const noexcept { return labels_; }

  // --- lookups for pass bodies ---
  const BufferResource& buffer(RgBuffer handle) const noexcept;
  const ImageResource& image(RgImage handle) const noexcept;
  // The layout an image is in during the currently executing pass (after that pass's barriers).
  ImageLayout image_layout(RgImage handle) const noexcept;
  // A whole-image view: the one an import was given, or one created at compile for an image used
  // as an attachment (null otherwise), which the graph owns and retires at reset.
  ImageViewHandle image_view(RgImage handle) const noexcept;
  // Extent of the current raster pass's attachments.
  Extent2D render_area() const noexcept { return render_area_; }
  // After execute(): the layout an imported image was left in.
  ImageLayout final_layout(RgImage handle) const noexcept;
  // After execute(): the passes in order, and the CPU's wall nanoseconds each took to record — its
  // barriers, its rendering scope and its body. What a frame whose recording was slow is named by
  // (docs/subsystems/gfx.md, "Render graph v0"; renderer.md, "What a frame waits for").
  u32 pass_count() const noexcept { return passes_.size(); }
  const char* pass_name(u32 pass) const noexcept {
    return pass < passes_.size() ? passes_[pass].name : "";
  }
  i64 pass_cpu_ns(u32 pass) const noexcept {
    return pass < passes_.size() ? passes_[pass].cpu_ns : 0;
  }

  struct Stats {
    u32 passes = 0;
    u32 buffers = 0;
    u32 images = 0;
    u32 transient_buffers = 0;
    u32 transient_images = 0;
    u32 buffer_barriers = 0;
    u32 image_barriers = 0;
    u32 layout_transitions = 0;
    u32 raster_passes = 0;
    u32 labels = 0;  // the pass labels the last execute() recorded: `passes` with labels on, else 0
  };
  const Stats& stats() const noexcept { return stats_; }

  // After compile(): the barriers emitted before `pass`'s body, buffers first and then images,
  // in the engine's vocabulary — what a test asserts the masks on (a declared write implies the
  // read; gfx.md, "Render graph v0"). An index past the count gives all-None masks.
  struct BarrierMasks {
    PipelineStage src_stage = PipelineStage::None;
    MemoryAccess src_access = MemoryAccess::None;
    PipelineStage dst_stage = PipelineStage::None;
    MemoryAccess dst_access = MemoryAccess::None;
  };
  u32 pass_barrier_count(u32 pass) const noexcept;
  BarrierMasks pass_barrier(u32 pass, u32 index) const noexcept;

  // **Lifetimes** (R4 stage 2; gfx.md, "Render graph v0"): every resource of the graph, buffers in
  // declaration order and then images, with the first and the last pass that declares a use of it
  // (`k_unused` for a resource imported and never used) and whether its first use writes. Read
  // from the declarations on request and kept nowhere, so a frame that does not ask pays nothing.
  // It is what a transient heap would pack from: two resources whose [first, last] do not meet
  // could share memory, if neither is imported.
  static constexpr u32 k_unused = ~u32{0};
  struct Lifetime {
    const char* name = "";
    bool image = false;
    bool imported = false;
    bool first_writes = false;  // the first use is a write (a clear, an attachment, a store)
    u32 first = k_unused;       // pass indices, as pass_name() takes them
    u32 last = k_unused;
    u64 bytes = 0;  // a buffer's size, an image's allocation (VMA's); a transient's after compile()
  };
  void lifetimes(Vector<Lifetime>& out) const;

 private:
  friend class PassBuilder;

  struct State {
    PipelineStage stage = PipelineStage::None;
    MemoryAccess access = MemoryAccess::None;
    ImageLayout layout = ImageLayout::Undefined;
    bool written = false;  // the last access wrote
    // The barrier that ordered this resource's readers behind its last write, which a later
    // reader in another stage widens rather than going unordered (~0: none to widen).
    u32 barrier = ~u32{0};
  };
  struct BufferNode {
    const char* name;
    RgBufferDesc desc;
    BufferResource resource;  // allocated at compile for transients
    bool imported = false;
    State state;  // initial state (imports) then evolving state during compile
    bool has_producer = false;
  };
  struct ImageNode {
    const char* name;
    RgImageDesc desc;
    ImageResource resource;
    ImageViewHandle view;     // the import's, or created at compile when used as an attachment
    bool view_owned = false;  // created by the graph: retired at reset
    bool imported = false;
    State state;
    ImageLayout final_layout = ImageLayout::Undefined;
    ImageLayout requested_final = ImageLayout::Undefined;
    bool has_producer = false;
  };
  struct Use {
    bool is_image;
    u32 index;
    Access access;
    bool write;
  };
  // A raster pass's attachment: the clear value is the colour or, for depth, `clear.float32[0]`.
  struct Attachment {
    u32 image;
    LoadOp load;
    ClearColor clear;
    bool depth;
  };
  struct Pass {
    const char* name;
    PassKind kind;
    ExecuteFn execute;
    void* context;
    u32 first_use = 0;
    u32 use_count = 0;
    u32 first_attachment = 0;
    u32 attachment_count = 0;
    Extent2D area{};  // explicit render area for attachment-less raster passes
    u32 first_buffer_barrier = 0;
    u32 buffer_barrier_count = 0;
    u32 first_image_barrier = 0;
    u32 image_barrier_count = 0;
    u32 first_layout = 0;  // into image_layouts_: layout per image use, in use order
    i64 cpu_ns = 0;        // what execute() took to record it
  };
  // The barriers compile() derives, in the backend's own records so execute() hands them over as
  // they are: defined in src/render_graph.cpp, allocated once with the graph and reused by every
  // frame's compile, like the vectors above.
  struct Barriers;

  void add_use(u32 pass, bool is_image, u32 index, Access access, bool write);
  void add_attachment(u32 pass, u32 image, LoadOp load, const ClearColor& clear, bool depth);
  void set_pass_area(u32 pass, u32 width, u32 height);
  bool allocate_transients(std::string* error);
  bool create_attachment_views(std::string* error);
  void begin_rendering(CommandList commands, const Pass& pass);
  void compute_barriers();

  const Device* device_;
  FrameContext* frames_ = nullptr;  // where reset() retires what the graph made (set_frames)
  mem::Arena arena_;
  Vector<BufferNode> buffers_;
  Vector<ImageNode> images_;
  Vector<Use> uses_;
  Vector<Attachment> attachments_;
  Vector<Pass> passes_;
  Barriers* barriers_ = nullptr;
  Vector<ImageLayout> pass_image_layouts_;  // per (pass, image) layout during that pass
  u32 current_pass_ = ~u32{0};
  Extent2D render_area_{};
  bool compiled_ = false;
  bool serialize_ = false;
  bool labels_ = false;
  Stats stats_;
};

}  // namespace engine::gfx
