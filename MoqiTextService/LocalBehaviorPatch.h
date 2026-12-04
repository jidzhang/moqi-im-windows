// LocalBehaviorPatch.h —— 产品行为补丁体的纯生成逻辑（原 RimeCore.cpp 内联）。
// 独立成头是为了可单测：local_behavior_patch_test.cpp 锁定每一行输出。
// 背景（10-26 事故）：产品配置与白盒考卷 yaml 脱节曾让 d3 假摔 8 点——
// 本函数的输出就是产品配置的唯一权威，任何改动必须先过这里的锁定用例。
#ifndef MOQI_LOCAL_BEHAVIOR_PATCH_H_
#define MOQI_LOCAL_BEHAVIOR_PATCH_H_

#include <json/json.h>

#include <cstdio>
#include <string>

#include "JsonSafeRead.h"

namespace Moqi {

// 参数：
//   cfg        = local_behavior.json（缺字段 = 关闭/默认）
//   contextual = contextual_config.json（只读 bigram_rerank.mixed_pair）
//   lang       = 最终语法模型语言（空 = 无 gram：不输出任何 grammar/typo 行）
// 返回：完整 patch YAML 文本；无任何输出行时返回空串（调用方据此跳过落盘）。
inline std::string buildLocalBehaviorPatchBody(const Json::Value& cfg,
                                               const Json::Value& contextual,
                                               const std::string& lang) {
  std::string body = "# managed by moqi local engine\npatch:\n";
  int lines = 0;
  auto emit = [&](const std::string& line) {
    body += "  " + line + "\n";
    ++lines;
  };

  if (jsonBoolOf(cfg, "disable_slash_punct")) {
    emit("recognizer/patterns/punct: null");
  } else if (jsonBoolOf(cfg, "slash_punct_v_only")) {
    emit("recognizer/patterns/punct: \"^v([0-9]|10|[A-Za-z]+)$\"");
  }
  if (jsonBoolOf(cfg, "disable_unicode_trigger")) {
    emit("recognizer/patterns/unicode: null");
  }
  if (jsonBoolOf(cfg, "disable_number_trigger")) {
    emit("recognizer/patterns/number: null");
  }
  if (jsonBoolOf(cfg, "disable_lunar_trigger")) {
    emit("recognizer/patterns/gregorian_to_lunar: null");
  }
  if (jsonBoolOf(cfg, "disable_calculator")) {
    emit("recognizer/patterns/calculator: null");
  }
  if (jsonBoolOf(cfg, "disable_aux_lookup")) {
    emit("engine/translators/-: table_translator@frost_aux");
    emit("engine/filters/-: lua_filter@*aux_lookup_filter");
  }
  // MixedPair 默认开（Go defaultBigramRerankConfig）；关闭时不再禁用学习。
  // contextual 非对象（手改坏）按默认走，绝不抛。
  bool rerankMixed = true;
  if (contextual.isObject()) {
    const Json::Value& br = contextual["bigram_rerank"];
    if (br.isObject() && br["mixed_pair"].isBool()) {
      rerankMixed = br["mixed_pair"].asBool();
    }
  }
  if (rerankMixed) {
    emit("translator/disable_user_dict_for_patterns: "
         "[\".*[bcdfhjklmpqstvwxyz]$\"]");
  }

  if (!lang.empty()) {
    emit("grammar/language: " + lang);
    emit("translator/contextual_suggestions: true");
    // 手填罚分优先；否则按出厂模型给 -4（wanxiang 本地模型为 0）。
    double penalty = -4;
    const Json::Value& pv = jsonMemberOf(cfg, "grammar_penalty");
    if (pv.isNumeric()) {
      penalty = pv.asDouble();
      if (penalty < -20 || penalty > 0) penalty = -4;
    } else if (lang.find("wanxiang") != std::string::npos) {
      penalty = 0;
    }
    char buf[64];
    std::snprintf(buf, sizeof(buf), "grammar/non_collocation_penalty: %g",
                  penalty);
    emit(buf);
    // melt_eng 权重 0.01 **不要上调**（2026-11-30 配对 A/B 实测）：调到
    // 1.0/2.0 会让英文词劫持短混拼码（的车→December、的啊→dead、不太→不同、
    // 你来→你了、死人→私人…），d3 −0.65 超守卫线 0.3。英文候选的可见性改由
    // librime C++ 过滤器 en_keep_filter 在分页前解决（输入不像拼音时英文候选
    // 领先；只挂全拼方案 rime_frost），权重维持原值。Go 侧镜像
    // moqi-ime/input_methods/rime/local_behavior.go 同此值。
    emit("melt_eng/initial_quality: 0.01");
    emit("reduce_english_filter/mode: all");
    emit("translator/sentence_quality_boost: -2");
  }
  // 纠错四边（换位/多打/错键/漏打）不依赖 gram，无 gram 也要开
  // （2026-11-07 修复：此前绑在 gram 检测的 if 里，std/lite/wiki 三档
  // 的 gram 因 <50MB 门槛未加载时，纠错功能整块被跳过——用户真机
  // 实报 zhnedebulai 不纠的根因）。
  emit("translator/enable_transpose: true");
  emit("translator/transpose_credibility: -8");
  // 纠错扫描窗口（bug#26 韵母盲区修复）：4 覆盖韵母起始区。
  emit("translator/correction_scan_window: 4");
  emit("translator/enable_deletion: true");
  emit("translator/deletion_credibility: -8");
  emit("translator/enable_substitution: true");
  emit("translator/substitution_credibility: -8");
  emit("translator/enable_insertion: true");
  emit("translator/insertion_credibility: -8");
  emit("translator/typo_second_pass: true");
  emit("translator/typo_second_pass_max_input_length: 12");
  emit("translator/typo_second_pass_insert_after: 5");
  // 竞争晋升（compete v2，2026-11-08 用户裁决采纳）：二遍最优纠错候选
  // quality≥2（顶层质量档）时晋升 #1。错字维度 top1 +15~21，正常输入
  // d1/d4/d5 逐位零扰动、真机黑盒 100 例逐例一致；代价 d2 −0.25、
  // d3 native −0.15（ime 0）。证据=62 §二十二-二十三。
  emit("translator/typo_second_pass_compete_floor: 2");
  // 前缀惯性（2026-11-25，引擎组句层）：续打时与上一整音节帧显示文字一致
  // 的路径按字加分，引擎要改写已显示的字，分数优势必须盖过它。每字 0.75 分：
  // 产品栈扫参 0.5~1.5 分终句持平、2 分起拦掉纠正掉分（−16 句/867 句）；
  // 1 分在短句整句卷上实付 −4 句，0.75 分 +2 句。取值依据见 80 号交接。
  emit("translator/stable_prefix_bias: [0.75]");
  if (lines == 0) return "";
  return body;
}

}  // namespace Moqi

#endif  // MOQI_LOCAL_BEHAVIOR_PATCH_H_