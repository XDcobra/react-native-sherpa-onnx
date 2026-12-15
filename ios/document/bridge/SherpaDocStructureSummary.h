#pragma once

#include "SoValueObjC.h"
#include "document/DocStructureJsValue.h"

static inline NSDictionary *SherpaDocStructureSummary(const TxtStructure &st) {
  return SoValueToNSDictionary(sherpaonnx::BuildStructureSummary(st));
}
