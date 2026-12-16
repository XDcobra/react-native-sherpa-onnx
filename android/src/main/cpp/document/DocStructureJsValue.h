#pragma once

#include "common/SoValue.h"
#include "textbuffer/TxtStructure.h"

namespace sherpaonnx {

// Only the summary crosses the bridge. Reading blocks and runs stay native.
inline so::Value BuildStructureSummary(const TxtStructure& st) {
  using so::Value;
  auto out = Value::MakeMap();
  out.Set("format", Value::String(st.format));
  out.Set("version", Value::Int(st.version));
  out.Set("blockCount", Value::Int(st.blocks.size()));
  auto sections = Value::MakeArray();
  sections.Reserve(st.sections.size());
  for (const auto& sec : st.sections) {
    auto m = Value::MakeMap();
    m.Set("sectionIndex", Value::Int(sec.sectionIndex));
    m.Set("href", Value::String(sec.href));
    m.Set("kind", Value::String(sec.kind));
    m.Set("titleSource", Value::String(sec.titleSource));
    if (!sec.title.empty()) m.Set("title", Value::String(sec.title));
    if (!sec.label.empty()) m.Set("label", Value::String(sec.label));
    m.Set("utf16Start", Value::Int(sec.utf16Start));
    m.Set("utf16End", Value::Int(sec.utf16End));
    m.Set("firstBlock", Value::Int(sec.firstBlock));
    m.Set("blockCount", Value::Int(sec.blockCount));
    sections.Push(std::move(m));
  }
  out.Set("sections", std::move(sections));
  auto meta = Value::MakeMap();
  if (!st.title.empty()) meta.Set("title", Value::String(st.title));
  if (!st.creator.empty()) meta.Set("creator", Value::String(st.creator));
  if (!st.language.empty()) meta.Set("language", Value::String(st.language));
  out.Set("metadata", std::move(meta));
  return out;
}

}  // namespace sherpaonnx
