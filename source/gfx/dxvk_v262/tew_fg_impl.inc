  namespace {
    struct TewFgPushConstants {
      float invW;
      float invH;
      float blendT;
      float pad;
    };

    struct TewFgResources {
      dxvk::mutex           mutex;
      DxvkDevice*           device = nullptr;
      VkShaderModule        vsModule = VK_NULL_HANDLE;
      VkShaderModule        fsModule = VK_NULL_HANDLE;
      VkDescriptorSetLayout setLayout = VK_NULL_HANDLE;
      VkPipelineLayout      pipelineLayout = VK_NULL_HANDLE;
      Rc<DxvkSampler>       sampler;
      std::unordered_map<VkFormat, VkPipeline> pipelines;
      Rc<DxvkImage>         prevImage;
      Rc<DxvkImageView>     prevView;
      Rc<DxvkImageView>     interpolated;
      bool                  hasPrev = false;

      void discardHistoryLocked() {
        hasPrev = false;
        interpolated = nullptr;
        prevView = nullptr;
        prevImage = nullptr;
      }

      void clearLocked() {
        if (device) {
          auto vk = device->vkd();
          for (auto& kv : pipelines)
            vk->vkDestroyPipeline(vk->device(), kv.second, nullptr);
          if (vsModule) vk->vkDestroyShaderModule(vk->device(), vsModule, nullptr);
          if (fsModule) vk->vkDestroyShaderModule(vk->device(), fsModule, nullptr);
          if (pipelineLayout) vk->vkDestroyPipelineLayout(vk->device(), pipelineLayout, nullptr);
          if (setLayout) vk->vkDestroyDescriptorSetLayout(vk->device(), setLayout, nullptr);
        }
        pipelines.clear();
        vsModule = VK_NULL_HANDLE;
        fsModule = VK_NULL_HANDLE;
        pipelineLayout = VK_NULL_HANDLE;
        setLayout = VK_NULL_HANDLE;
        sampler = nullptr;
        discardHistoryLocked();
        device = nullptr;
      }

      bool ensureInitLocked(DxvkDevice* dev) {
        if (device == dev && pipelineLayout && sampler != nullptr)
          return true;
        if (device)
          clearLocked();
        device = dev;
        auto vk = dev->vkd();

        VkShaderModuleCreateInfo vsInfo = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO };
        vsInfo.codeSize = sizeof(dxvk_present_vert);
        vsInfo.pCode = dxvk_present_vert;
        if (vk->vkCreateShaderModule(vk->device(), &vsInfo, nullptr, &vsModule) != VK_SUCCESS)
          return false;

        VkShaderModuleCreateInfo fsInfo = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO };
        fsInfo.codeSize = sizeof(tew_fg_frag);
        fsInfo.pCode = tew_fg_frag;
        if (vk->vkCreateShaderModule(vk->device(), &fsInfo, nullptr, &fsModule) != VK_SUCCESS)
          return false;

        std::array<VkDescriptorSetLayoutBinding, 2> bindings = {{
          { 0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT },
          { 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT },
        }};
        VkDescriptorSetLayoutCreateInfo setInfo = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
        setInfo.bindingCount = bindings.size();
        setInfo.pBindings = bindings.data();
        if (vk->vkCreateDescriptorSetLayout(vk->device(), &setInfo, nullptr, &setLayout) != VK_SUCCESS)
          return false;

        VkPushConstantRange pcRange = { };
        pcRange.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
        pcRange.size = sizeof(TewFgPushConstants);
        VkPipelineLayoutCreateInfo plInfo = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
        plInfo.setLayoutCount = 1;
        plInfo.pSetLayouts = &setLayout;
        plInfo.pushConstantRangeCount = 1;
        plInfo.pPushConstantRanges = &pcRange;
        if (vk->vkCreatePipelineLayout(vk->device(), &plInfo, nullptr, &pipelineLayout) != VK_SUCCESS)
          return false;

        DxvkSamplerKey sk = { };
        sk.setFilter(VK_FILTER_LINEAR, VK_FILTER_LINEAR, VK_SAMPLER_MIPMAP_MODE_NEAREST);
        sk.setAddressModes(
          VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
          VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
          VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE);
        sk.setUsePixelCoordinates(false);
        sampler = dev->createSampler(sk);
        return sampler != nullptr;
      }

      VkPipeline getPipelineLocked(VkFormat dstFormat) {
        auto it = pipelines.find(dstFormat);
        if (it != pipelines.end())
          return it->second;
        auto vk = device->vkd();

        std::array<VkPipelineShaderStageCreateInfo, 2> stages = { };
        stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
        stages[0].module = vsModule;
        stages[0].pName = "main";
        stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
        stages[1].module = fsModule;
        stages[1].pName = "main";

        VkPipelineRenderingCreateInfo rtInfo = { VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO };
        rtInfo.colorAttachmentCount = 1;
        rtInfo.pColorAttachmentFormats = &dstFormat;

        VkPipelineVertexInputStateCreateInfo vi = { VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO };
        VkPipelineInputAssemblyStateCreateInfo ia = { VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO };
        ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        VkPipelineViewportStateCreateInfo vp = { VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO };
        VkPipelineRasterizationStateCreateInfo rs = { VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO };
        rs.cullMode = VK_CULL_MODE_NONE;
        rs.polygonMode = VK_POLYGON_MODE_FILL;
        rs.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
        rs.lineWidth = 1.0f;
        constexpr uint32_t sampleMask = 0x1;
        VkPipelineMultisampleStateCreateInfo ms = { VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO };
        ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
        ms.pSampleMask = &sampleMask;
        VkPipelineColorBlendAttachmentState cba = { };
        cba.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                             VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
        VkPipelineColorBlendStateCreateInfo cb = { VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO };
        cb.attachmentCount = 1;
        cb.pAttachments = &cba;
        static const std::array<VkDynamicState, 2> dynStates = {
          VK_DYNAMIC_STATE_VIEWPORT_WITH_COUNT,
          VK_DYNAMIC_STATE_SCISSOR_WITH_COUNT,
        };
        VkPipelineDynamicStateCreateInfo dyn = { VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO };
        dyn.dynamicStateCount = dynStates.size();
        dyn.pDynamicStates = dynStates.data();

        VkGraphicsPipelineCreateInfo pci = { VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, &rtInfo };
        pci.stageCount = stages.size();
        pci.pStages = stages.data();
        pci.pVertexInputState = &vi;
        pci.pInputAssemblyState = &ia;
        pci.pViewportState = &vp;
        pci.pRasterizationState = &rs;
        pci.pMultisampleState = &ms;
        pci.pColorBlendState = &cb;
        pci.pDynamicState = &dyn;
        pci.layout = pipelineLayout;
        pci.basePipelineIndex = -1;

        VkPipeline pipe = VK_NULL_HANDLE;
        if (vk->vkCreateGraphicsPipelines(vk->device(), VK_NULL_HANDLE, 1, &pci, nullptr, &pipe) != VK_SUCCESS)
          return VK_NULL_HANDLE;
        pipelines.insert({ dstFormat, pipe });
        return pipe;
      }
    };

    TewFgResources g_tewFgRes;
  }

  void tewFgReset(DxvkDevice* device) {
    std::unique_lock lock(g_tewFgRes.mutex);
    if (!device || g_tewFgRes.device == device)
      g_tewFgRes.clearLocked();
  }

  void tewFgDiscardHistory(DxvkDevice* device) {
    std::unique_lock lock(g_tewFgRes.mutex);
    if (g_tewFgRes.device == device)
      g_tewFgRes.discardHistoryLocked();
  }

  void tewFgCaptureFrame(
          DxvkDevice*          device,
    const DxvkContextObjects&  ctx,
    const Rc<DxvkImageView>&   srcView) {
    std::unique_lock lock(g_tewFgRes.mutex);
    g_tewFgRes.hasPrev = false;
    auto srcImg = srcView->image();
    if (srcImg->info().sampleCount != VK_SAMPLE_COUNT_1_BIT)
      return;
    if (!(srcImg->info().usage & VK_IMAGE_USAGE_TRANSFER_SRC_BIT))
      return;
    if (!g_tewFgRes.ensureInitLocked(device))
      return;

    VkExtent3D ext = srcImg->info().extent;
    VkFormat fmt = srcImg->info().format;
    if (!g_tewFgRes.prevImage || g_tewFgRes.prevImage->info().extent != ext
     || g_tewFgRes.prevImage->info().format != fmt
     || g_tewFgRes.prevImage->info().colorSpace != srcImg->info().colorSpace) {
      g_tewFgRes.discardHistoryLocked();
      constexpr VkFormatFeatureFlags2 required = VK_FORMAT_FEATURE_2_COLOR_ATTACHMENT_BIT
        | VK_FORMAT_FEATURE_2_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
      if (srcView->info().format != fmt || (device->getFormatFeatures(fmt).optimal & required) != required)
        return;

      DxvkImageCreateInfo imgInfo = { };
      imgInfo.type          = VK_IMAGE_TYPE_2D;
      imgInfo.format        = fmt;
      imgInfo.sampleCount   = VK_SAMPLE_COUNT_1_BIT;
      imgInfo.extent        = ext;
      imgInfo.mipLevels     = 1;
      imgInfo.numLayers     = 1;
      imgInfo.usage         = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
      imgInfo.stages        = VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
      imgInfo.access        = VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT;
      imgInfo.tiling        = VK_IMAGE_TILING_OPTIMAL;
      imgInfo.layout        = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
      imgInfo.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
      imgInfo.colorSpace    = srcImg->info().colorSpace;
      imgInfo.debugName     = "TEW1 FG history";
      DxvkImageViewKey vk = { };
      vk.viewType   = VK_IMAGE_VIEW_TYPE_2D;
      vk.usage      = VK_IMAGE_USAGE_SAMPLED_BIT;
      vk.format     = srcView->info().format;
      vk.aspects    = VK_IMAGE_ASPECT_COLOR_BIT;
      vk.mipIndex   = 0;
      vk.mipCount   = 1;
      vk.layerIndex = 0;
      vk.layerCount = 1;
      try {
        g_tewFgRes.prevImage = device->createImage(imgInfo, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        g_tewFgRes.prevView = g_tewFgRes.prevImage->createView(vk);

        // Write the midpoint in the guest back buffer's format and color space.
        // The standard DXVK blitter performs the final conversion to the display.
        imgInfo.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
        imgInfo.stages = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
        imgInfo.access = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT;
        imgInfo.debugName = "TEW1 FG midpoint";
        vk.usage = imgInfo.usage;
        auto image = device->createImage(imgInfo, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        g_tewFgRes.interpolated = image->createView(vk);
      } catch (const DxvkError& e) {
        g_tewFgRes.discardHistoryLocked();
        Logger::warn(str::format("TEW1 FG allocation failed: ", e.message()));
        return;
      }
    }

    VkImageSubresourceRange sub = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
    std::array<VkImageMemoryBarrier2, 2> pre = {{
      { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2, nullptr,
        VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_READ_BIT,
        VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_READ_BIT,
        srcImg->info().layout, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
        VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, srcImg->handle(), sub },
      { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2, nullptr,
        VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_2_TRANSFER_BIT,
        VK_ACCESS_2_SHADER_READ_BIT | VK_ACCESS_2_TRANSFER_WRITE_BIT,
        VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
        VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
        VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, g_tewFgRes.prevImage->handle(), sub },
    }};
    VkDependencyInfo dep = { VK_STRUCTURE_TYPE_DEPENDENCY_INFO };
    dep.imageMemoryBarrierCount = pre.size();
    dep.pImageMemoryBarriers = pre.data();
    ctx.cmd->cmdPipelineBarrier(DxvkCmdBuffer::ExecBuffer, &dep);

    VkImageCopy2 region = { VK_STRUCTURE_TYPE_IMAGE_COPY_2 };
    region.srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
    region.dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
    region.extent = ext;
    VkCopyImageInfo2 copyInfo = { VK_STRUCTURE_TYPE_COPY_IMAGE_INFO_2 };
    copyInfo.srcImage = srcImg->handle();
    copyInfo.srcImageLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    copyInfo.dstImage = g_tewFgRes.prevImage->handle();
    copyInfo.dstImageLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    copyInfo.regionCount = 1;
    copyInfo.pRegions = &region;
    ctx.cmd->cmdCopyImage(DxvkCmdBuffer::ExecBuffer, &copyInfo);

    std::array<VkImageMemoryBarrier2, 2> post = {{
      { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2, nullptr,
        VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_READ_BIT,
        VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT,
        VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, srcImg->info().layout,
        VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, srcImg->handle(), sub },
      { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2, nullptr,
        VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
        VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_READ_BIT,
        VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
        VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, g_tewFgRes.prevImage->handle(), sub },
    }};
    dep.imageMemoryBarrierCount = post.size();
    dep.pImageMemoryBarriers = post.data();
    ctx.cmd->cmdPipelineBarrier(DxvkCmdBuffer::ExecBuffer, &dep);

    g_tewFgRes.prevImage->trackInitialization(sub);
    ctx.cmd->track(srcImg, DxvkAccess::Read);
    ctx.cmd->track(g_tewFgRes.prevImage, DxvkAccess::Write);
    g_tewFgRes.hasPrev = true;
  }

  Rc<DxvkImageView> tewFgInterpolate(
          DxvkDevice*          device,
    const DxvkContextObjects&  ctx,
    const Rc<DxvkImageView>&   currView,
          float                blendT) {
    std::unique_lock lock(g_tewFgRes.mutex);
    auto currImg = currView->image();
    const auto& dstView = g_tewFgRes.interpolated;
    if (g_tewFgRes.device != device || !g_tewFgRes.hasPrev || !dstView
     || currImg->info().sampleCount != VK_SAMPLE_COUNT_1_BIT
     || dstView->info().format != currView->info().format
     || dstView->image()->info().colorSpace != currImg->info().colorSpace
     || dstView->image()->info().extent != currImg->info().extent)
      return nullptr;

    VkPipeline pipe = g_tewFgRes.getPipelineLocked(dstView->info().format);
    if (!pipe)
      return nullptr;

    VkImageMemoryBarrier2 barrier = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2 };
    // Reuse only after the previous present blit finished sampling this image.
    barrier.srcStageMask = VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
    barrier.srcAccessMask = VK_ACCESS_2_SHADER_READ_BIT;
    barrier.dstAccessMask = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT;
    barrier.dstStageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
    barrier.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    barrier.newLayout = dstView->image()->pickLayout(VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.image = dstView->image()->handle();
    barrier.subresourceRange = dstView->imageSubresources();
    VkDependencyInfo dep = { VK_STRUCTURE_TYPE_DEPENDENCY_INFO };
    dep.imageMemoryBarrierCount = 1;
    dep.pImageMemoryBarriers = &barrier;
    ctx.cmd->cmdPipelineBarrier(DxvkCmdBuffer::ExecBuffer, &dep);

    VkExtent3D dstExtent = dstView->mipLevelExtent(0u);
    VkRenderingAttachmentInfo att = { VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO };
    att.imageView = dstView->handle();
    att.imageLayout = dstView->image()->pickLayout(VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    att.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    att.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    VkRenderingInfo ri = { VK_STRUCTURE_TYPE_RENDERING_INFO };
    ri.renderArea.extent = { dstExtent.width, dstExtent.height };
    ri.layerCount = 1;
    ri.colorAttachmentCount = 1;
    ri.pColorAttachments = &att;
    ctx.cmd->cmdBeginRendering(&ri);

    VkViewport viewport = { 0.0f, 0.0f, float(dstExtent.width), float(dstExtent.height), 0.0f, 1.0f };
    VkRect2D scissor = { { 0, 0 }, { dstExtent.width, dstExtent.height } };
    ctx.cmd->cmdSetViewport(1, &viewport);
    ctx.cmd->cmdSetScissor(1, &scissor);
    ctx.cmd->cmdBindPipeline(DxvkCmdBuffer::ExecBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);

    VkDescriptorSet set = ctx.descriptorPool->alloc(g_tewFgRes.setLayout);
    std::array<VkDescriptorImageInfo, 2> imgs = {{
      { g_tewFgRes.sampler->handle(), g_tewFgRes.prevView->handle(), VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL },
      { g_tewFgRes.sampler->handle(), currView->handle(), currImg->info().layout },
    }};
    std::array<VkWriteDescriptorSet, 2> writes = {{
      { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, set, 0, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &imgs[0] },
      { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, set, 1, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &imgs[1] },
    }};
    ctx.cmd->updateDescriptorSets(writes.size(), writes.data());
    ctx.cmd->cmdBindDescriptorSet(DxvkCmdBuffer::ExecBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS,
      g_tewFgRes.pipelineLayout, set, 0, nullptr);

    TewFgPushConstants pc = { 1.0f / float(dstExtent.width), 1.0f / float(dstExtent.height), blendT, 0.0f };
    ctx.cmd->cmdPushConstants(DxvkCmdBuffer::ExecBuffer, g_tewFgRes.pipelineLayout,
      VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(pc), &pc);
    ctx.cmd->cmdDraw(3, 1, 0, 0);
    ctx.cmd->cmdEndRendering();

    barrier.srcAccessMask = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT;
    barrier.srcStageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
    barrier.dstAccessMask = VK_ACCESS_2_SHADER_READ_BIT;
    barrier.dstStageMask = VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
    barrier.oldLayout = dstView->image()->pickLayout(VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    barrier.newLayout = dstView->image()->info().layout;
    ctx.cmd->cmdPipelineBarrier(DxvkCmdBuffer::ExecBuffer, &dep);

    dstView->image()->trackInitialization(barrier.subresourceRange);
    ctx.cmd->track(dstView->image(), DxvkAccess::Write);
    ctx.cmd->track(g_tewFgRes.sampler);
    ctx.cmd->track(g_tewFgRes.prevImage, DxvkAccess::Read);
    ctx.cmd->track(currImg, DxvkAccess::Read);
    return dstView;
  }
