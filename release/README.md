# 发布签名公钥

`pith-release.pub` 是 pith Release 产物的 Ed25519 公钥（keyId `pith-release-2026`）。

```bash
pith plugin trust release/pith-release.pub --key-id pith-release-2026
pith verify pith-<version>-linux-x86_64.tar.gz \
  --sig pith-<version>-linux-x86_64.tar.gz.sig.json --key-id pith-release-2026
```

签名机制见 README「发布产物」与 `docs/28-插件SDK-v1.md` 的 Ed25519 实现。

## 发布运维

```bash
./scripts/release_ops.sh list
./scripts/release_ops.sh upload <tag> dist --replace
./scripts/release_ops.sh rebuild <tag>
./scripts/release_ops.sh delete <tag> --yes [--purge-tag]
```

自签证书环境设置 `PITH_GITEA_INSECURE=1`；token 默认从 `PITH_GITEA_TOKEN`
或 git credential 读取。
