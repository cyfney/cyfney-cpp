#pragma once

#ifndef CYF_COBS_H_
#define CYF_COBS_H_

#include <stddef.h>
#include <stdint.h>

#include "buffer_view.h"
#include "fixed_buffer.h"

namespace cyf {
namespace cobs {

/**
 * @brief Byte-block output callback for Encode().
 *
 * @param bytes   Start of the bytes to emit.
 * @param length  Number of bytes to emit.
 * @param context Opaque pointer forwarded from the caller; may be nullptr.
 */
using WriteCallback = void (*)(const uint8_t* bytes, size_t length, void* context);

/**
 * @brief Errors reported by Decoder.
 *
 * An error remains set until reset_error() or a successfully decoded frame.
 * Idle delimiters do not change the current error.
 */
enum class ErrorCode : uint8_t {
  kNone = 0,       /**< No error. */
  kBufferOverflow, /**< Payload exceeds the decoder capacity. */
  kTruncatedFrame, /**< Delimiter received before the current group was complete. */
};

/**
 * @brief Returns the maximum encoded frame size for a payload.
 *
 * The bound @c n + (n >> 7) + 2 is a division-free over-estimate of
 * @c n + ceil(n / 254) + 2, the exact worst case of COBS.
 *
 * @param data_length Number of payload bytes.
 * @return Maximum frame size in bytes, including the delimiter.
 */
constexpr inline size_t MaxEncodedLength(size_t data_length) noexcept { return data_length + (data_length >> 7) + 2; }

/**
 * @brief Encodes a payload and emits the frame through a callback.
 *
 * The callback may be invoked several times per frame; the final call carries the delimiter.
 * Invalid input or a null callback produces no output.
 *
 * @param data    Start of the payload; may be nullptr only when @p length is zero.
 * @param length  Number of payload bytes.
 * @param write   Output callback; nullptr disables output.
 * @param context Opaque pointer forwarded to @p write.
 */
inline void Encode(const uint8_t* data, size_t length, WriteCallback write, void* context) noexcept;

/**
 * @brief Encodes a payload into a caller-owned buffer.
 *
 * @param data         Start of the payload; may be nullptr only when @p length is zero.
 * @param length       Number of payload bytes.
 * @param out_buffer   Destination buffer.
 * @param out_capacity Size of @p out_buffer; must be at least MaxEncodedLength(@p length).
 * @return Frame size in bytes, or 0 if the arguments are invalid or the buffer is too small.
 */
inline size_t Encode(const uint8_t* data, size_t length, uint8_t* out_buffer, size_t out_capacity) noexcept;

/**
 * @brief Encodes a payload into a stack-allocated FixedBuffer.
 *
 * @tparam MaxPayloadSize Largest accepted payload in bytes.
 * @param data   Start of the payload; may be nullptr only when @p length is zero.
 * @param length Number of payload bytes.
 * @return Encoded frame, or an empty buffer if @p length exceeds @p MaxPayloadSize.
 */
template <size_t MaxPayloadSize>
inline FixedBuffer<uint8_t, MaxEncodedLength(MaxPayloadSize)> Encode(const uint8_t* data, size_t length) noexcept;

/**
 * @brief Incremental COBS frame decoder.
 *
 * Feed bytes with Decode(); a non-null BufferView marks a completed frame.
 * Truncated frames and payloads larger than @p MaxPayloadSize are discarded and resynchronized.
 *
 * @tparam MaxPayloadSize Maximum accepted payload in bytes.
 */
template <size_t MaxPayloadSize>
class Decoder {
  static_assert(MaxPayloadSize > 0, "Decoder requires MaxPayloadSize > 0");

 public:
  constexpr Decoder() noexcept : decoded_(ZeroInitTag{}) {}

  /** @brief Returns the current error code. */
  constexpr ErrorCode error() const noexcept { return error_; }

  /** @brief Clears the error code without discarding a partial frame. */
  void reset_error() noexcept;

  /**
   * @brief Consumes one byte of the stream.
   *
   * The returned view remains valid only until the next Decode() call.
   *
   * @param byte Next input byte.
   * @return A view of the decoded payload when a frame completes, otherwise an empty view.
   */
  BufferView Decode(uint8_t byte) noexcept;

 private:
  void ResetState() noexcept;

  enum class State : uint8_t {
    kIdle,      /**< No frame in progress. */
    kCollect,   /**< In frame; the current group is not full. */
    kFullGroup, /**< In frame; the current group is a 0xFF run. */
  };

  Decoder(const Decoder&) = delete;
  Decoder& operator=(const Decoder&) = delete;

  FixedBuffer<uint8_t, MaxPayloadSize> decoded_;
  uint8_t code_left_ = 0;
  State state_ = State::kIdle;
  ErrorCode error_ = ErrorCode::kNone;
};

namespace detail {

constexpr uint8_t kFrameDelimiter = 0x00;
constexpr uint8_t kFullCode = 0xFF;
constexpr size_t kMaxRun = 254;

/**
 * @brief Encodes a COBS block without the frame delimiter.
 *
 * @return Number of bytes written, or 0 for invalid arguments or insufficient capacity.
 */
inline size_t EncodeBlock(const uint8_t* data, size_t length, uint8_t* buffer, size_t capacity) noexcept {
  const size_t required = MaxEncodedLength(length) - 1;
  if ((buffer == nullptr) || (capacity < required) || ((data == nullptr) && (length > 0))) {
    return 0;
  }

  size_t out = 0;
  size_t code_index = 0;
  uint8_t code = 1;
  buffer[out++] = 0;

  for (size_t i = 0; i < length; ++i) {
    if (data[i] == 0) {
      buffer[code_index] = static_cast<uint8_t>(code);
      code_index = out;
      buffer[out++] = 0;
      code = 1;
    } else {
      buffer[out++] = data[i];
      ++code;
      if (code == kFullCode) {
        buffer[code_index] = kFullCode;
        code_index = out;
        buffer[out++] = 0;
        code = 1;
      }
    }
  }
  buffer[code_index] = static_cast<uint8_t>(code);
  return out;
}

}  // namespace detail

inline void Encode(const uint8_t* data, size_t length, WriteCallback write, void* context) noexcept {
  if ((write == nullptr) || ((data == nullptr) && (length > 0))) {
    return;
  }

  const size_t group_capacity = (length < detail::kMaxRun) ? (length + 1) : (detail::kMaxRun + 1);
  uint8_t group[group_capacity];
  size_t group_size = 1;
  uint8_t code = 1;

  for (size_t i = 0; i < length; ++i) {
    if (data[i] == 0) {
      group[0] = static_cast<uint8_t>(code);
      write(group, group_size, context);
      group_size = 1;
      code = 1;
    } else {
      group[group_size++] = data[i];
      ++code;
      if (code == detail::kFullCode) {
        group[0] = detail::kFullCode;
        write(group, group_size, context);
        group_size = 1;
        code = 1;
      }
    }
  }
  group[0] = static_cast<uint8_t>(code);
  write(group, group_size, context);
  const uint8_t delimiter = detail::kFrameDelimiter;
  write(&delimiter, 1, context);
}

inline size_t Encode(const uint8_t* data, size_t length, uint8_t* out_buffer, size_t out_capacity) noexcept {
  if ((out_buffer == nullptr) || (out_capacity < MaxEncodedLength(length)) || ((data == nullptr) && (length > 0))) {
    return 0;
  }

  const size_t encoded = detail::EncodeBlock(data, length, out_buffer, out_capacity - 1);
  if (encoded == 0) {
    return 0;
  }
  out_buffer[encoded] = detail::kFrameDelimiter;
  return encoded + 1;
}

template <size_t MaxPayloadSize>
inline FixedBuffer<uint8_t, MaxEncodedLength(MaxPayloadSize)> Encode(const uint8_t* data, size_t length) noexcept {
  FixedBuffer<uint8_t, MaxEncodedLength(MaxPayloadSize)> buffer;
  if (length > MaxPayloadSize) {
    return buffer;
  }
  buffer.Resize(Encode(data, length, buffer.data(), MaxEncodedLength(MaxPayloadSize)));
  return buffer;
}

template <size_t MaxPayloadSize>
void Decoder<MaxPayloadSize>::reset_error() noexcept {
  error_ = ErrorCode::kNone;
}

template <size_t MaxPayloadSize>
BufferView Decoder<MaxPayloadSize>::Decode(uint8_t byte) noexcept {
  if (byte == detail::kFrameDelimiter) {
    if (state_ != State::kIdle) {
      if (code_left_ == 0) {
        error_ = ErrorCode::kNone;
        const BufferView view(decoded_.data(), decoded_.size());
        ResetState();
        return view;
      }
      error_ = ErrorCode::kTruncatedFrame;
    }
    ResetState();
    return {nullptr, 0};
  }

  if (code_left_ == 0) {
    if ((state_ == State::kCollect) && !decoded_.PushBack(0)) {
      error_ = ErrorCode::kBufferOverflow;
      ResetState();
      return {nullptr, 0};
    }
    code_left_ = static_cast<uint8_t>(byte - 1);
    state_ = (byte == detail::kFullCode) ? State::kFullGroup : State::kCollect;
  } else {
    if (!decoded_.PushBack(byte)) {
      error_ = ErrorCode::kBufferOverflow;
      ResetState();
      return {nullptr, 0};
    }
    --code_left_;
  }
  return {nullptr, 0};
}

template <size_t MaxPayloadSize>
void Decoder<MaxPayloadSize>::ResetState() noexcept {
  decoded_.Clear();
  code_left_ = 0;
  state_ = State::kIdle;
}

}  // namespace cobs
}  // namespace cyf
#endif
