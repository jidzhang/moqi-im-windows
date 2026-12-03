#pragma once

#include <cstdint>
#include <cstring>
#include <string>

namespace Moqi {
namespace Proto {

class FrameBuffer {
public:
  // 单帧上限 16MB：JSON 响应最大的是 onMenu 全菜单（~15KB），AI 推送也远
  // 小于此值。损坏/恶意长度前缀（例如 4GB）以前会让 nextFrame 永远返回
  // false、缓冲区无限增长直到进程被 OOM 杀掉——2026-11-05 代码通读发现。
  static constexpr std::uint32_t kMaxFrameBytes = 16u * 1024u * 1024u;

  void append(const char *data, size_t len) { buffer_.append(data, len); }

  bool nextFrame(std::string &payload) {
    if (buffer_.size() < sizeof(std::uint32_t)) {
      return false;
    }

    std::uint32_t payloadSize = 0;
    std::memcpy(&payloadSize, buffer_.data(), sizeof(payloadSize));
    if (payloadSize > kMaxFrameBytes) {
      // 流已失步，不可能再恢复：置位 overflow 让上层断连重连（协议语义=
      // 单连接内帧序不可信时必须重来，不能靠猜边界）。
      overflow_ = true;
      return false;
    }
    if (buffer_.size() < sizeof(payloadSize) + payloadSize) {
      return false;
    }

    payload.assign(buffer_.data() + sizeof(payloadSize), payloadSize);
    buffer_.erase(0, sizeof(payloadSize) + payloadSize);
    return true;
  }

  bool overflowed() const { return overflow_; }

  void clear() {
    buffer_.clear();
    overflow_ = false;
  }

private:
  std::string buffer_;
  bool overflow_ = false;
};

inline std::string framePayload(const std::string &payload) {
  std::string framed(sizeof(std::uint32_t), '\0');
  const auto payloadSize = static_cast<std::uint32_t>(payload.size());
  std::memcpy(&framed[0], &payloadSize, sizeof(payloadSize));
  framed.append(payload);
  return framed;
}

// The wire payload is JSON (protojson-compatible naming); framing stays a
// 4-byte little-endian length prefix. Kept header-only for pipe framing.
#include <json/json.h>
#include <memory>

inline bool serializeJsonMessage(const Json::Value &message,
                                 std::string &framedPayload) {
  // 每键 4 次 RPC 都走这里。Builder 初始化后只读、无人改动，多线程并发
  // 读安全；复用常驻 Builder 免去每次调用重建 9 键 settings map 的
  // malloc/free（1.9.6 上此项开销比真正序列化还大）。writeString 内部
  // 仍是每次新建 writer，无跨调用状态。
  static const Json::StreamWriterBuilder kWriterBuilder = [] {
    Json::StreamWriterBuilder b;
    b["commentStyle"] = "None";
    b["indentation"] = "";
    return b;
  }();
  framedPayload = framePayload(Json::writeString(kWriterBuilder, message));
  return true;
}

inline bool parseJsonPayload(const std::string &payload, Json::Value &message) {
  // 同上：Builder 常驻只读；reader 仍每次新建（生命周期只覆盖一次 parse，
  // 不上 thread_local——本头文件也被 TSF DLL 包含，DLL 进第三方进程，
  // 非平凡 TLS 析构在 Win7/动态卸载场景是隐患）。
  static const Json::CharReaderBuilder kReaderBuilder;
  Json::String errors;
  std::unique_ptr<Json::CharReader> reader(kReaderBuilder.newCharReader());
  return reader->parse(payload.data(), payload.data() + payload.size(),
                       &message, &errors);
}

} // namespace Proto
} // namespace Moqi
