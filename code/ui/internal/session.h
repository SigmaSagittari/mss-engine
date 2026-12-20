#pragma once

#include <string>

#include "core/datastructure/span.h"

namespace mss::ui {

// 一个本地客户端或一个 Worker 独占一个会话，串行调用。会话持有各模式局面、搜索池、进度及网络模型。
struct Session {
    enum class Error {
        InvalidJson, InvalidRequest, UnknownEndpoint, // 文本、字段、路径
        InvalidState, IllegalAction, InvalidFragment, // 局面、操作、分享片段
        ModelMismatch, NoTask, BudgetExceeded         // 模型缺失或不匹配、任务不存在、资源超限
    };

    Session();
    ~Session();
    Session(const Session &) = delete;
    Session &operator=(const Session &) = delete;

    // 仅这两个入口可与 handle 并发。编号对应调用方的 task，过期信号不会取消新请求。
    void stop(int task);
    // task/progress {task,detail?}。找盘返回计数，搜索消费上一份快照并预约下一份。
    // detail 为胜率格号或效率招法下标，-1 省略胜率明细或取效率推荐招。终态始终完整。
    std::string progress(int task, int detail) const;

    // 原生文件与 Worker 直接传递 W64 的 357314 个 float32，成功后会话独占副本。
    bool loadModel(int rows, int cols, span<const float> weights);

    // 长任务可传正整数 task。task/stop 与 task/progress 由原生传输层直接处理。
    // 中止首层或复盘时返回 {cancelled:true}，可原样重试；中止续搜时返回可恢复的当前快照。
    // 找盘 advance 省略 attemptBudget 时持续到命中或停止。
    // HTTP POST 与 Worker 消息共用 path 和 UTF-8 JSON 对象。以下路径统一加 /api/ 前缀。
    // 成功 {ok:true,data:输出}，失败 {ok:false,error:Error 枚举名}。空输入或输出为 {}。
    // 每次 advance 仅推进给定额度，返回后由调用方决定继续或停止。stop 释放任务并保留已发布快照。
    //
    // 通用字段
    //   Spec = {rows,cols,mines}，各边 1..100，格号从 0 行优先。seed 为高位在前的 32 位十六进制串。
    //   Ratio = {numerator,denominator}。超出 JS 安全范围的计数和预算统一用十进制串。
    //   Action = {kind:open|chord|flag|unflag,cell}；Move = {kind:open|chord,cell,addFlags,removeFlags}，
    //   掩码位序同 Topology。flags、requested、opening 均为互异格号数组。
    //   Board = {rows,cols,mines,cells,flags,opens,candidates?}，cells 为行优先字符串，字符 ?012345678MS。分析中默认全部旗已使用。
    //   candidates 是独立的 G 标记格号数组，效率分析可指定数字格双击，M/S 为强制雷/安全。Layout = {rows,cols,mines,layout}，layout 为行优先 01 串。
    //   Replay = {rows,cols,mines,source,actions,cursor}，source 为 {seed,firstCell} 或 {layout}，
    //   未布雷 firstCell 为 null。actions 为 Action 数组，cursor 为已执行的原始操作数。
    //   Play = {board:Board,state:Running|Won|Lost,generated,cursor,length,clicks,actions:Action[]}，length 与 actions 均包含未来操作，按原始顺序记录 {kind,cell}。
    //
    // 种子局布雷后附 seed，终局附 layout,threeBV,solvedThreeBV，Lost 另附 exploded 格号。
    // session/info {} -> {version,buildTime,templateCount,maxThreads,modelLoaded,modelRows,modelCols,shapeAlgo}。
    // 未加载模型时行列为 0。WASM 线程上限为 1。
    // Play
    // play/probability {} 仅用于进行中的对局，返回 {totalWays,mineProbability}，已揭格为 null。
    // play/new、play/action、play/seek、play/eff/accept、editor/play、reviewer/play 可传 probability 布尔值，默认关闭。
    // 开启时进行中的至多 1024 格对局随 Play 返回 probability；更大盘面单独请求。
    // 找盘采纳后 cursor 为零时附 opening 最大零区格号，普通开局和分享码不保存。
    //   play/new {rows,cols,mines,seed?} -> Play，标准难度也传 Spec。省略种子时由会话生成。
    //   play/action Action 或 {kind:playUntilNoSafe} -> Play，自动操作逐次记入原始流。
    //   play/seek {cursor} -> Play，向后逐次 Game::undo，向前重放。保留已生成雷图和失败前历史；
    //   拖动不截断，只有新有效操作覆盖未来。play/analysis {} -> Board，play/editor {} -> Layout（未布雷时按当前规格独立随机布雷，保留原局）。
    //   短边超过 16 格时，终局 zini 与找盘命中的 dom 均返回 -1，表示未计算精确最少击数。
    //   play/result {} -> {zini}，仅终局可查询。
    //   play/reviewer {} -> {length,rows,cols,mines,generated,efficiencySupported}（须终局，载入复盘并定位到起点）。
    //   play/eff/start {rows,cols,mines,seed,target:Ratio,extraClicks} -> Progress，续搜时以 nextSeed 启动。
    //   play/eff/advance {attemptBudget}、play/eff/progress {}、play/eff/stop {} -> Progress。
    //   Progress = {status:Searching|Found|Stopped,attempts,domCalls,nextSeed}，命中另带 {seed,opening,board:Layout,threeBV,dom}。
    //   每次拒绝后通过 EffBoardGen 回调检查本批额度。play/eff/accept {} -> Play，采用命中雷图。
    //
    // Analysis
    //   analysis/set Board -> Board，analysis/edit {changes?:[{cell,value}],flags?,opens?,candidates?} -> Board。
    //   仅实旗或 opens 改变时仅失效 ThrP。G 改变时结束旧搜索并保留概率，观测改变时全部失效。
    //   analysis/probability {} -> {totalWays,mineProbability}，概率数组按格号排列，已揭格为 null。
    // 无解时附 checkError:None|BasicConflict|MineCountConflict|ComponentConflict。
    //   settings {shapeAlgo:auto|autoSA} -> {templateCount}
    //   analysis/cell {cell,risk?:{prefix,eventLimit}} -> {cell,mineProbability,outcomes,risk?:{body,compensation,restrictions}}，未揭格的 outcomes 对应数字 0..8 和爆炸。
    //   胜率和效率搜索的 start、advance 可传 play:true，在当前对局上独立搜索，不修改分析草稿。
    //   analysis/winrate/start {config:WinConfig,requested?}、analysis/winrate/advance {nodeBudget}、
    //   analysis/winrate/stop {} -> WinResult。analysis/thrp/start {config:ThrConfig,requested?}、
    //   analysis/thrp/advance {queryBudget}、analysis/thrp/stop {} -> ThrResult。
    //   省略 requested 时取 G 格（胜率仅取未揭格），无 G 或显式 [] 时自动选招。指定 ThrP 格同时匹配单开格和双击中心。
    //   WinConfig = {exact?:{layoutLimit,threads,rootMode,cacheMemoryLimit},
    //     anytime?:{rootWidth,secondWidth,deeperWidth,templatePrefix,risk?:{coarsePrefix,eventLimit},recommendationBudget?}}。
    //   ThrConfig = {exact?:{scoring:ThrP|Eff|Ceff|ZiniMatch,minThrP:Ratio,jointLimit,jointMemoryBytes,queryLimit},
    //     fallback:None|JavaSafeEff|Network|PreferNetwork,winRate?:WinConfig}，JavaSafeEff 使用 winRate。
    //   Network 要求会话模型支持当前盘面，PreferNetwork 在模型缺失或尺寸不支持时使用 JavaSafeEff。
    //   两种搜索输出均含 {engine,searching,moves,recommended}，recommended 为 moves 下标数组，无推荐为 []。
    //   WinResult.engine = None|Safe|LowRisk|Anytime|BruteForce，moves 每项含 cell；LowRisk 附 safety，
    //   BruteForce 附 wins 和顶层 layouts,nodes；Anytime 附 value,depth,outcomes:[{digit,value}],
    //   history:[{depth,value}] 和顶层 completion,reason,nodes,completedDepth。
    //   ThrResult.engine = None|MoveProof|BruteForce|JavaSafeEff|Network，moves 每项含 move:Move。
    //   MoveProof 返回顶层 kind，JavaSafeEff 返回顶层 source，Network 每招附 score,safe。
    //   BruteForce 顶层含 scoring,minThrPPercent,completion,totalLayouts,eligibleLayouts,queries,rootDomCalls，每招附
    //   score,completed,won,reachedUpperBound,distribution:[{ratio:Ratio,won,discarded,unsearched}]，
    //   won 数组下标为额外击数，零击比值为 1/0。零达标与尚无完整批次通过 eligibleLayouts 和 completion 区分。
    //
    // Board Editor
    //   editor/inspect {board:Layout,showDom:bool,budget?} -> {numbers,threeBV}，numbers 行优先，雷为 9。
    //   showDom 为 false 时跳过 DOM；为 true 时调用 Dom::plan 并附 {clicks,moves:Move[]}。
    //   budget 为总击数上限，省略或 -1 不限，超限 clicks=-1 且 moves=[]。全雷图仅供编辑。
    //   editor/play {} -> Play，从当前自摆雷图开局。
    //
    // Reviewer
    //   旧回放 legacy:true 可包含 playUntilNoSafe 和 idle，返回 ends 对应每个原始决策结束后的帧下标。
    //   reviewer/load Replay | {fragment} -> {length,rows,cols,mines,generated,efficiencySupported}，length 为决策手数。reviewer/frame {index} -> {board:Board,clicks,move?}，
    // 0..length 为决策前帧，length 为末帧，浏览独立于评分进度。reviewer/next {mode:Efficiency|WinRate,config}
    //   效率复盘的 BruteForce 结果另含 scoring，取值与 ThrConfig.exact.scoring 一致。
    //   -> {done,first,decision,board,clicks,endClicks,move,grade,loss?,candidates:[{move,score?}],engine}，结束时仅 {done:true}。
    //   config 分别为 ThrConfig 或 WinConfig。效率从末手向前评分，胜率从首手向后评分。每次处理一手，取消后重试同一手。
    //   效率仅支持初、中、高级。正分对零分时 loss 为字符串 "∞"。效率附 proved,island:{kind,before?,spent?,after?}，胜率附 hasSafe,playedSafe。
    //   reviewer/play {index} -> Play，从非末帧继续，只保留此前的原始操作。reviewer/editor {} -> Layout，读取已生成的原始雷图。
    //   reviewer/analysis {index} -> Board，复制当前帧决策前的可见局面、实旗和 opens。
    //
    // 分享与模型
    //   url/encode {mode:Play|Analysis|Editor|Reviewer} -> {fragment}，取对应当前状态，分别为 #p、#a、#e。
    //   url/decode {fragment} -> {mode,state}，校验成功再恢复对应模式，state 分别为 Play、Board、Layout。
    //   model/load {rows,cols,weights} -> {rows,cols}，weights 为 357314 个有限 W64 浮点数，失败保留旧模型。
    std::string handle(const std::string &path, const std::string &jsonBody);

  private:
    struct State;
    State *state; // 会话独占，随会话构造和销毁。
};

} // 命名空间 mss::ui
