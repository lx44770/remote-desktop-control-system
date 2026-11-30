# 项目约束规则

## 规则 1：非确认性对话先做提示词生成
- **确认性对话**（如「继续执行」「好的」「可以」「确认」「开始吧」等）→ 直接执行，不重复生成提示词。
- **非确认性对话**（新任务、新需求、模糊指令、补充要求）→ 先调用提示词生成 Skill（`prompt-generator`，必要时用 `prompt-optimizer-zh`）产出结构化提示词，再按该提示词执行任务。
- 执行时先简要说明生成的提示词要点，便于用户校正方向。

## 规则 2：MCP 辅助与上下文记忆
- **Sequential Thinking**（`mcp_Sequential_Thinking_sequentialthinking`）：多步/复杂任务先拆解推理，再动手。
- **Context7**（`mcp_context7_resolve-library-id` + `mcp_context7_query-docs`）：涉及第三方库/API 用法时查官方文档，不凭记忆编 API。
- **Memory**（`mcp_Memory_create_entities` / `mcp_Memory_add_observations` / `mcp_Memory_search_nodes`）：
  - 任务开始前检索相关已有记忆，避免重复决策；
  - 重要结论、需求决策、协议约定、踩坑经验、待办事项产生后，及时写入 Memory；
  - 结束一个阶段时保存本轮上下文要点（做了什么、结论、下一步）。
