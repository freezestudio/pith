#pragma once

// `pith sign` / `pith verify`：发布产物的 Ed25519 签名与验签。

namespace pi::cli {

// argv[0] == "sign" 或 "verify"。
int run_sign_command(int argc, char** argv);

} // namespace pi::cli
