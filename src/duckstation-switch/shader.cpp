#include "util/gpu_device.h"
#include "common/error.h"
#include "glslang/Include/glslang_c_interface.h"
#include "glslang/Public/resource_limits_c.h"

namespace {
struct GlslangProcess
{
  bool ready = glslang_initialize_process();
  ~GlslangProcess()
  {
    if (ready)
      glslang_finalize_process();
  }
};
}

bool SwitchCompileShader(GPUShaderStage stage, GPUShaderLanguage language, std::string_view source,
                         const char* entry, DynamicHeapArray<u8>* out, Error* error)
{
  static GlslangProcess process;
  static constexpr glslang_stage_t stages[] = {GLSLANG_STAGE_VERTEX, GLSLANG_STAGE_FRAGMENT,
                                                GLSLANG_STAGE_GEOMETRY, GLSLANG_STAGE_COMPUTE};
  if (!process.ready || language != GPUShaderLanguage::GLSLVK || stage >= GPUShaderStage::MaxCount)
  {
    Error::SetStringView(error, "Vulkan GLSL compiler or shader stage unavailable.");
    return false;
  }
  const std::string text(source);
  glslang_input_t input{};
  input.language = GLSLANG_SOURCE_GLSL;
  input.stage = stages[static_cast<size_t>(stage)];
  input.client = GLSLANG_CLIENT_VULKAN;
  input.client_version = GLSLANG_TARGET_VULKAN_1_0;
  input.target_language = GLSLANG_TARGET_SPV;
  input.target_language_version = GLSLANG_TARGET_SPV_1_0;
  input.code = text.c_str();
  input.default_version = 450;
  input.default_profile = GLSLANG_NO_PROFILE;
  input.messages = static_cast<glslang_messages_t>(GLSLANG_MSG_SPV_RULES_BIT | GLSLANG_MSG_VULKAN_RULES_BIT);
  input.resource = glslang_default_resource();
  std::unique_ptr<glslang_shader_t, decltype(&glslang_shader_delete)> shader(glslang_shader_create(&input),
                                                                          glslang_shader_delete);
  std::unique_ptr<glslang_program_t, decltype(&glslang_program_delete)> program(glslang_program_create(),
                                                                              glslang_program_delete);
  if (!shader || !program)
  {
    Error::SetStringView(error, "Failed to allocate glslang compiler.");
    return false;
  }
  if (entry && std::strcmp(entry, "main") != 0)
    glslang_shader_set_source_entry_point(shader.get(), entry);
  if (!glslang_shader_preprocess(shader.get(), &input) || !glslang_shader_parse(shader.get(), &input))
  {
    Error::SetStringFmt(error, "glslang compile failed: {}", glslang_shader_get_info_log(shader.get()));
    return false;
  }
  glslang_program_add_shader(program.get(), shader.get());
  if (!glslang_program_link(program.get(), input.messages))
  {
    Error::SetStringFmt(error, "glslang link failed: {}", glslang_program_get_info_log(program.get()));
    return false;
  }
  glslang_program_SPIRV_generate(program.get(), input.stage);
  const size_t size = glslang_program_SPIRV_get_size(program.get()) * sizeof(u32);
  if (!size)
  {
    Error::SetStringView(error, "glslang produced no SPIR-V.");
    return false;
  }
  out->resize(size);
  std::memcpy(out->data(), glslang_program_SPIRV_get_ptr(program.get()), size);
  return true;
}
