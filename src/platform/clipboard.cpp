#include "platform/clipboard.hpp"

#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#if defined(_WIN32)
#include <windows.h>
#include <objbase.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <cstdint>

#include <algorithm>
#include "platform/win32_utf8.hpp"
#else
#include <sys/wait.h>

#include <csignal>
#include <cstdio>
#endif

namespace pi::platform {

#if defined(_WIN32)

Result<std::string> read_clipboard_text() {
  if (::OpenClipboard(nullptr) == 0) {
    return fail("无法打开 Windows 剪贴板");
  }
  struct Closer {
    ~Closer() { ::CloseClipboard(); }
  } closer;
  const HANDLE data = ::GetClipboardData(CF_UNICODETEXT);
  if (data == nullptr) {
    return fail("剪贴板没有可用文本");
  }
  const auto* text = static_cast<const wchar_t*>(::GlobalLock(data));
  if (text == nullptr) {
    return fail("无法读取剪贴板文本");
  }
  const std::wstring_view view{text};
  std::string out = detail::from_wide(view);
  ::GlobalUnlock(data);
  return out;
}

namespace {

// CF_DIB/CF_DIBV5 没有 BMP 文件头；补一个 BITMAPFILEHEADER 后交给 WIC
// 解码，再编码成 PNG。这样保持内部统一输出 PNG，不依赖 GDI+。
Result<std::string> dib_to_png(HGLOBAL data) {
  const std::size_t total = ::GlobalSize(data);
  const auto* dib = static_cast<const BITMAPINFOHEADER*>(::GlobalLock(data));
  if (dib == nullptr || total < sizeof(BITMAPINFOHEADER)) {
    if (dib != nullptr) {
      ::GlobalUnlock(data);
    }
    return fail("剪贴板 DIB 数据无效");
  }
  const std::size_t header_size = dib->biSize;
  std::size_t palette_bytes = 0;
  if (dib->biBitCount <= 8) {
    const std::size_t colors =
        dib->biClrUsed != 0 ? dib->biClrUsed : (std::size_t{1} << dib->biBitCount);
    palette_bytes = colors * 4;
  } else if (dib->biCompression == BI_BITFIELDS &&
             dib->biSize == sizeof(BITMAPINFOHEADER)) {
    palette_bytes = 3 * sizeof(DWORD);
  }
  if (header_size > total || header_size + palette_bytes > total) {
    ::GlobalUnlock(data);
    return fail("剪贴板 DIB 头长度无效");
  }

  BITMAPFILEHEADER file_header{};
  file_header.bfType = 0x4D42; // 'BM'
  file_header.bfSize = static_cast<DWORD>(sizeof(file_header) + total);
  file_header.bfOffBits =
      static_cast<DWORD>(sizeof(file_header) + header_size + palette_bytes);

  std::vector<BYTE> bmp(sizeof(file_header) + total);
  std::memcpy(bmp.data(), &file_header, sizeof(file_header));
  std::memcpy(bmp.data() + sizeof(file_header), dib, total);
  ::GlobalUnlock(data);

  const HRESULT com_result = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
  const bool uninit_com = SUCCEEDED(com_result);

  std::string png;
  {
  using Microsoft::WRL::ComPtr;
  ComPtr<IWICImagingFactory> factory;
  HRESULT hr = ::CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                  IID_PPV_ARGS(&factory));
  if (FAILED(hr)) {
    if (uninit_com) {
      ::CoUninitialize();
    }
    return fail("无法创建 WIC 工厂");
  }

  ComPtr<IStream> input;
  hr = ::CreateStreamOnHGlobal(nullptr, TRUE, &input);
  if (SUCCEEDED(hr)) {
    hr = input->Write(bmp.data(), static_cast<ULONG>(bmp.size()), nullptr);
  }
  if (SUCCEEDED(hr)) {
    LARGE_INTEGER zero{};
    hr = input->Seek(zero, STREAM_SEEK_SET, nullptr);
  }
  ComPtr<IWICBitmapDecoder> decoder;
  if (SUCCEEDED(hr)) {
    hr = factory->CreateDecoderFromStream(input.Get(), nullptr, WICDecodeMetadataCacheOnLoad,
                                          &decoder);
  }
  ComPtr<IWICBitmapFrameDecode> frame;
  if (SUCCEEDED(hr)) {
    hr = decoder->GetFrame(0, &frame);
  }
  UINT width = 0;
  UINT height = 0;
  if (SUCCEEDED(hr)) {
    hr = frame->GetSize(&width, &height);
  }
  ComPtr<IWICFormatConverter> converter;
  if (SUCCEEDED(hr)) {
    hr = factory->CreateFormatConverter(&converter);
  }
  if (SUCCEEDED(hr)) {
    hr = converter->Initialize(frame.Get(), GUID_WICPixelFormat32bppBGRA,
                               WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom);
  }

  ComPtr<IStream> output;
  if (SUCCEEDED(hr)) {
    hr = ::CreateStreamOnHGlobal(nullptr, TRUE, &output);
  }
  ComPtr<IWICBitmapEncoder> encoder;
  if (SUCCEEDED(hr)) {
    hr = factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder);
  }
  if (SUCCEEDED(hr)) {
    hr = encoder->Initialize(output.Get(), WICBitmapEncoderNoCache);
  }
  ComPtr<IWICBitmapFrameEncode> out_frame;
  if (SUCCEEDED(hr)) {
    hr = encoder->CreateNewFrame(out_frame.GetAddressOf(), nullptr);
  }
  if (SUCCEEDED(hr)) {
    hr = out_frame->Initialize(nullptr);
  }
  if (SUCCEEDED(hr)) {
    hr = out_frame->SetSize(width, height);
  }
  WICPixelFormatGUID format = GUID_WICPixelFormat32bppBGRA;
  if (SUCCEEDED(hr)) {
    hr = out_frame->SetPixelFormat(&format);
  }
  if (SUCCEEDED(hr)) {
    hr = out_frame->WriteSource(converter.Get(), nullptr);
  }
  if (SUCCEEDED(hr)) {
    hr = out_frame->Commit();
  }
  if (SUCCEEDED(hr)) {
    hr = encoder->Commit();
  }

  if (SUCCEEDED(hr)) {
    HGLOBAL memory = nullptr;
    hr = ::GetHGlobalFromStream(output.Get(), &memory);
    if (SUCCEEDED(hr) && memory != nullptr) {
      const std::size_t size = ::GlobalSize(memory);
      const auto* bytes = static_cast<const char*>(::GlobalLock(memory));
      if (bytes != nullptr) {
        png.assign(bytes, size);
        ::GlobalUnlock(memory);
      }
    }
  }
  } // COM 对象先析构，再 CoUninitialize
  if (uninit_com) {
    ::CoUninitialize();
  }
  if (png.empty()) {
    return fail("剪贴板 DIB 转换为 PNG 失败");
  }
  return png;
}

} // namespace

Result<std::string> read_clipboard_image_bytes() {
  // 浏览器/截图工具常以注册格式 "PNG" 放一份现成 PNG；直接取字节即可。
  if (::OpenClipboard(nullptr) == 0) {
    return fail("无法打开 Windows 剪贴板");
  }
  struct Closer {
    ~Closer() { ::CloseClipboard(); }
  } closer;
  const UINT png_format = ::RegisterClipboardFormatW(L"PNG");
  if (png_format != 0) {
    const HANDLE data = ::GetClipboardData(png_format);
    if (data != nullptr) {
      const std::size_t size = ::GlobalSize(data);
      const auto* bytes = static_cast<const char*>(::GlobalLock(data));
      if (bytes != nullptr && size > 0) {
        std::string out{bytes, size};
        ::GlobalUnlock(data);
        return out;
      }
      if (bytes != nullptr) {
        ::GlobalUnlock(data);
      }
    }
  }
  if (const HANDLE dib = ::GetClipboardData(CF_DIBV5); dib != nullptr) {
    if (auto png = dib_to_png(dib)) {
      return png;
    }
  }
  if (const HANDLE dib = ::GetClipboardData(CF_DIB); dib != nullptr) {
    if (auto png = dib_to_png(dib)) {
      return png;
    }
  }
  return fail("剪贴板没有可用的图片（PNG/DIB）");
}

Result<void> write_clipboard_text(std::string_view text) {
  const std::wstring wide = detail::to_wide(text);
  if (::OpenClipboard(nullptr) == 0) {
    return fail("无法打开 Windows 剪贴板");
  }
  struct Closer {
    ~Closer() { ::CloseClipboard(); }
  } closer;
  if (::EmptyClipboard() == 0) {
    return fail("无法清空 Windows 剪贴板");
  }
  const std::size_t bytes = (wide.size() + 1) * sizeof(wchar_t);
  HGLOBAL memory = ::GlobalAlloc(GMEM_MOVEABLE, bytes);
  if (memory == nullptr) {
    return fail("剪贴板内存分配失败");
  }
  void* target = ::GlobalLock(memory);
  if (target == nullptr) {
    ::GlobalFree(memory);
    return fail("剪贴板内存锁定失败");
  }
  std::memcpy(target, wide.c_str(), bytes);
  ::GlobalUnlock(memory);
  if (::SetClipboardData(CF_UNICODETEXT, memory) == nullptr) {
    ::GlobalFree(memory);
    return fail("写入 Windows 剪贴板失败");
  }
  // 所有权已转交系统，不能 GlobalFree。
  return {};
}

#else

namespace {

class SigpipeGuard {
public:
  SigpipeGuard() {
    struct sigaction ignore {};
    ignore.sa_handler = SIG_IGN;
    sigemptyset(&ignore.sa_mask);
    ignore.sa_flags = 0;
    ::sigaction(SIGPIPE, &ignore, &previous_);
    active_ = true;
  }
  ~SigpipeGuard() {
    if (active_) {
      ::sigaction(SIGPIPE, &previous_, nullptr);
    }
  }
  SigpipeGuard(const SigpipeGuard&) = delete;
  SigpipeGuard& operator=(const SigpipeGuard&) = delete;

private:
  struct sigaction previous_ {};
  bool active_ = false;
};

bool run_capture(const std::string& command, std::string& out) {
  FILE* pipe = ::popen(command.c_str(), "r");
  if (pipe == nullptr) {
    return false;
  }
  char buffer[4096];
  while (true) {
    const std::size_t n = std::fread(buffer, 1, sizeof(buffer), pipe);
    if (n > 0) {
      out.append(buffer, n);
    }
    if (n < sizeof(buffer)) {
      break;
    }
  }
  const int status = ::pclose(pipe);
  return status >= 0 && WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

bool run_write(const std::string& command, std::string_view text) {
  SigpipeGuard guard;
  FILE* pipe = ::popen(command.c_str(), "w");
  if (pipe == nullptr) {
    return false;
  }
  const std::size_t written = text.empty() ? 0 : std::fwrite(text.data(), 1, text.size(), pipe);
  const int status = ::pclose(pipe);
  return written == text.size() && status >= 0 && WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

std::vector<std::string> text_read_commands() {
  if (const char* override_command = std::getenv("PITH_CLIPBOARD_TEXT_CMD");
      override_command != nullptr && *override_command != '\0') {
    return {override_command};
  }
#if defined(__APPLE__)
  return {"pbpaste"};
#else
  return {"wl-paste --no-newline", "xclip -selection clipboard -o",
          "xsel --clipboard --output"};
#endif
}

std::vector<std::string> image_read_commands() {
  if (const char* override_command = std::getenv("PITH_CLIPBOARD_IMAGE_CMD");
      override_command != nullptr && *override_command != '\0') {
    return {override_command};
  }
#if defined(__APPLE__)
  return {"pngpaste -"};
#else
  return {"wl-paste --no-newline --type image/png",
          "xclip -selection clipboard -t image/png -o"};
#endif
}

std::vector<std::string> write_commands() {
  if (const char* override_command = std::getenv("PITH_CLIPBOARD_CMD");
      override_command != nullptr && *override_command != '\0') {
    return {override_command};
  }
#if defined(__APPLE__)
  return {"pbcopy"};
#else
  return {"wl-copy --type text/plain", "xclip -selection clipboard",
          "xsel --clipboard --input"};
#endif
}

} // namespace

Result<std::string> read_clipboard_text() {
  for (const auto& command : text_read_commands()) {
    std::string text;
    if (run_capture(command, text)) {
      return text;
    }
  }
  return fail("剪贴板没有可用文本或读取命令不可用");
}

Result<std::string> read_clipboard_image_bytes() {
  for (const auto& command : image_read_commands()) {
    std::string bytes;
    if (run_capture(command, bytes) && !bytes.empty()) {
      return bytes;
    }
  }
  return fail("剪贴板没有可用图片或读取命令不可用");
}

Result<void> write_clipboard_text(std::string_view text) {
  const auto candidates = write_commands();
  for (const auto& command : candidates) {
    if (run_write(command, text)) {
      return {};
    }
  }
  return fail(candidates.empty() ? "没有可用的剪贴板命令"
                                 : "剪贴板命令失败: " + candidates.front());
}

#endif

} // namespace pi::platform
