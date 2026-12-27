# nightly-observation Specification

## Purpose

TBD - created by archiving change repair-chassis-order-and-acceptance-defects. Update Purpose after archive.

## Requirements

### Requirement: 共同夜跑强制核对源码清单

shared-rework 验收 SHALL 将缺失或无效的源码清单计为失败。

#### Scenario: 缺失

- **WHEN** 其他检查通过但所有候选位置均无清单
- **THEN** postcheck.json 记录 source_manifest.ok=false 和缺失原因，作业失败并非零退出

#### Scenario: 有效与无效对照

- **WHEN** 分别提供有效清单、空清单、散列不符或越界路径
- **THEN** 只有有效清单通过此项，普通模式无清单时仍可执行原有检查
