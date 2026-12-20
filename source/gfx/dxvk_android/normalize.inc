// Included inside namespace dxvk in the pinned compiler TU. HLSL normalize(0)
// is indefinite. Choose the zero vector only for proven vector normalizations.
// Never change scalar rsq, individual zero lanes, NaNs, or a precise sequence.
// The compiler streams instructions. Forget the candidate on control flow,
// intervening overwrites, another compiler on this thread or a new shader.
struct VectorNormalization {
  const DxbcCompiler *owner = nullptr;
  int vector = -1, length = -1, lane = -1, width = 0, factor = -1;
  DxbcRegSwizzle swizzle;
  bool inverse = false;
  static int temp(const DxbcRegister& r) {
    return r.type == DxbcOperandType::Temp && r.idxDim == 1 && !r.idx[0].relReg
      ? r.idx[0].offset : -1;
  }
  static bool plain(const DxbcRegister& r) {
    return !r.modifiers.test(DxbcRegModifier::Abs) && !r.modifiers.test(DxbcRegModifier::Neg);
  }
  void observe(const DxbcCompiler *compiler, const DxbcShaderInstruction& ins) {
    factor = -1;
    if (owner != compiler || ins.opClass == DxbcInstClass::ControlFlow ||
        ins.opClass == DxbcInstClass::HullShaderPhase) width = 0;
    owner = compiler;
    if (!ins.dstCount) return;
    const auto& dst = ins.dst[0];
    bool simple = ins.dstCount == 1 && !ins.modifiers.precise && !ins.modifiers.saturate;
    int dim = ins.op == DxbcOpcode::Dp3 ? 3 : ins.op == DxbcOpcode::Dp2 ? 2 :
              ins.op == DxbcOpcode::Dp4 ? 4 : 0;
    if (simple && dim && temp(dst) >= 0 && dst.mask.popCount() == 1 &&
        temp(ins.src[0]) >= 0 && temp(ins.src[0]) == temp(ins.src[1]) &&
        plain(ins.src[0]) && plain(ins.src[1]) && ins.src[0].swizzle == ins.src[1].swizzle) {
      vector = temp(ins.src[0]);
      swizzle = ins.src[0].swizzle;
      length = temp(dst);
      lane = 0;
      while (!dst.mask[lane]) ++lane;
      inverse = false;
      width = dim;
      for (int j = 0; j < dim; ++j)
        if (vector == length && dst.mask[swizzle[j]]) width = 0;
      return;
    }
    if (!width) return;
    if (!inverse && simple && ins.op == DxbcOpcode::Rsq && temp(dst) == length &&
        dst.mask.popCount() == 1 && dst.mask[lane] && temp(ins.src[0]) == length &&
        plain(ins.src[0]) && int(ins.src[0].swizzle[lane]) == lane) {
      inverse = true;
      return;
    }
    if (inverse && simple && (ins.op == DxbcOpcode::Mul || ins.op == DxbcOpcode::Mad)
        && int(dst.mask.popCount()) == width && plain(ins.src[0]) && plain(ins.src[1])) {
      for (int k = 0; k < 2; ++k) {
        if (temp(ins.src[k]) != length || temp(ins.src[1-k]) != vector) continue;
        bool match = true;
        for (int i = 0, j = 0; i < 4; ++i) if (dst.mask[i]) {
          match &= int(ins.src[k].swizzle[i]) == lane && ins.src[1-k].swizzle[i] == swizzle[j];
          ++j;
        }
        if (match) factor = k;
      }
    }
    for (uint32_t i = 0; i < ins.dstCount; ++i) {
      const auto& d = ins.dst[i];
      if (temp(d) == length && d.mask[lane]) width = 0;
      if (temp(d) == vector)
        for (int j = 0; j < width; ++j) if (d.mask[swizzle[j]]) width = 0;
    }
  }
  void lower(SpirvModule& module, uint32_t type, uint32_t count, DxbcRegisterValue *src) {
    if (factor < 0) return;
    const auto b = module.defBoolType();
    const auto bv = module.defVectorType(b, count);
    const auto zero = module.constfReplicant(0.0f, count);
    const auto all = module.opAll(b, module.opFOrdEqual(bv, src[1-factor].id, zero));
    const uint32_t lanes[] = {all, all, all, all};
    src[factor].id = module.opSelect(type, module.opCompositeConstruct(bv, count, lanes),
                                     zero, src[factor].id);
    factor = -1;
  }
};
static thread_local VectorNormalization normalization;
