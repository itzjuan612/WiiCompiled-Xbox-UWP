#pragma once

#include "types.hpp"

#include <array>

namespace aurora::gfx {
inline constexpr bool UseTextureBuffer = true;
// mkw100: enough for 2048 racers. set_frame_buffers (aurora_set_frame_buffers) sets them, before initialize().
inline uint64_t UniformBufferSize = 100663296; // 96 MiB (mkw100: 24 overflowed at 128 racers)
inline uint64_t VertexBufferSize = 67108864;   // 64 MiB (mkw100: was 5; 16 overflowed in 4P; 2048 racers used 44)
inline uint64_t IndexBufferSize = 33554432;    // 32 MiB (mkw100: was 2, overflowed at 128 racers; 2048 used 27)
inline uint64_t StorageBufferSize = 100663296; // 96 MiB (mkw100: was 8; 16 overflowed in 4P; 48 overflowed at 2048 racers)
inline uint64_t DeviceStorageSize = 3 * StorageBufferSize;
inline uint32_t StagingBuffersUsed = 5;
inline void set_frame_buffers(uint64_t vertex, uint64_t uniform, uint64_t index, uint64_t storage,
                              uint32_t stagingBuffers) noexcept {
  if (vertex != 0) VertexBufferSize = vertex;
  if (uniform != 0) UniformBufferSize = uniform;
  if (index != 0) IndexBufferSize = index;
  if (storage != 0) StorageBufferSize = storage;
  DeviceStorageSize = 3 * StorageBufferSize;
  if (stagingBuffers >= 2 && stagingBuffers <= 5) StagingBuffersUsed = stagingBuffers;
}


namespace detail {
inline uint32_t next_storage_base(uint32_t base, uint32_t staged, uint32_t alignment) noexcept {
  const uint32_t next = AURORA_ALIGN(base + staged, alignment);
  return next + StorageBufferSize <= DeviceStorageSize ? next : 0;
}

// mkw100: racer meshes that stay on the card for a whole race lie behind the frame's part of the same three buffers.
enum MeshBuffer : uint32_t { MeshVertices, MeshIndices, MeshArrays, MeshBuffers };
struct MeshRegion {
  uint32_t begin = 0;
  uint32_t size = 0; // 0: no room for them, they are copied every frame
};
// 24 characters with 12 vehicles each fill about half of it. Fields up to 255 racers, which have smaller buffers, draw no
// racers as instances.
inline constexpr std::array<uint32_t, MeshBuffers> MeshRegionSizes{16u << 20, 8u << 20, 24u << 20};
inline bool keeps_racer_meshes() noexcept { return StorageBufferSize >= 96u << 20; }

struct Resources {
  wgpu::Buffer vertexBuffer;
  wgpu::Buffer uniformBuffer;
  wgpu::Buffer indexBuffer;
  wgpu::Buffer storageBuffer;
  wgpu::BindGroupLayout staticBindGroupLayout;
  wgpu::BindGroup staticBindGroup;
  wgpu::BindGroupLayout uniformBindGroupLayout;
  wgpu::BindGroup uniformBindGroup;
  wgpu::Limits limits;
  std::array<MeshRegion, MeshBuffers> meshes{};
  AuroraStats stats{};
};

Resources& resources() noexcept;
} // namespace detail
} // namespace aurora::gfx
