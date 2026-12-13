# third_party

本目录保存构建时按需获取的第三方源码（`sqlite3`、`quickjs-ng`、`catch2`），
所有内容均由 [`cmake/ThirdParty.cmake`](../cmake/ThirdParty.cmake) 在 CMake 配置阶段
按固定版本与 SHA-256 校验和下载解压，目录内容已被 `.gitignore` 忽略，**不提交入库**。

| 目录 | 来源 | 固定版本 |
| --- | --- | --- |
| `sqlite/` | https://www.sqlite.org 官方 amalgamation | 3.55.0 |
| `quickjs/` | https://github.com/quickjs-ng/quickjs | v0.18.0 |
| `catch2/` | https://github.com/catchorg/Catch2 | v3.16.1 |

离线构建时可预先放置源码并通过 CMake 变量指向已有副本，跳过下载：

```sh
cmake -S . -B build -G Ninja \
  -DOUSIA_SQLITE_SOURCE_DIR=/path/to/sqlite-amalgamation \
  -DOUSIA_QUICKJS_SOURCE_DIR=/path/to/quickjs \
  -DOUSIA_CATCH2_SOURCE_DIR=/path/to/Catch2
```
