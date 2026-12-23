# 第三方代码与许可

本项目在实现 AOI 时参考并改写了以下开源实现（均为独立 C++17 重写，未直接拷贝源文件）：

| 项目 | 作者 | 许可 | 用途 |
|---|---|---|---|
| [disenone/AoiTesting](https://github.com/disenone/AoiTesting) | disenone | MIT | 九宫格（squares）实现思路：格内实体表、按半径过滤、每实体可见集合 |
| [fananchong/aoi](https://github.com/fananchong/aoi) | fananchong | MIT | 四叉树（QuadTree）实现思路：叶容量分裂、矩形查询 |

许可证全文保存在 `third_party/licenses/`：

- `third_party/licenses/AoiTesting.MIT.txt`（Copyright (c) 2021 disenone）
- `third_party/licenses/fananchong-aoi.MIT.txt`（Copyright (c) 2019 fananchong）

说明：

- 两个上游仓库均未在仓库内附带 LICENSE 文件；上表许可类型取自 GitHub API 返回的
  仓库元数据（`license.spdx_id = "MIT"` / `license = MIT`），许可证全文为标准 MIT 文本。
- 经验证的引用提交：
  - disenone/AoiTesting: `3e72c211ae6e83f9acf2bc480d8e9689dd74d7b6`（2021-11-24）
  - fananchong/aoi: 仓库 master 分支（2019 年更新）
- 若上游作者对使用方式有不同意见，以对方要求为准，可随时替换为本项目自有的等价实现
  （接口已隔离在 `include/aoi/aoi.hpp`）。

## Lua 5.4.7

官方 [源码包](https://www.lua.org/ftp/lua-5.4.7.tar.gz) 随项目分发，构建时校验 SHA-256 并编译静态库。[MIT 许可](third_party/licenses/lua.txt)。
