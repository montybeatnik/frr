# RIFT Commit Message Template

Use this block in every RIFT commit body.

```text
RFC Scope:
- RFC 9692: <sections and behavior implemented>
- RFC 9719: <sections and behavior implemented>

Implementation Notes:
- <what changed in code paths/data model/CLI/wire behavior>
- <assumptions/limitations/scaffold status>

Test Plan:
1. Build:
   - <build command/image build target>
2. Unit tests:
   - <test names/commands>
3. Lab validation (containerlab):
   - <topology + node config preconditions>
   - <show commands and expected outputs>
4. Negative/recovery checks:
   - <failure/restart/withdraw cases and expected behavior>
```

Suggested commit style:
- Subject line: `riftd: <short change summary>`
- Keep the body explicit about RFC section mapping and observable test evidence.
