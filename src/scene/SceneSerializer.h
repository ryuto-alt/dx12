#pragma once

#include <memory>
#include <string>
#include <vector>
#include <entt/entt.hpp>

namespace dx12e
{

class Scene;

class SceneSerializer
{
public:
    // ── 直列化の直前フック（シーケンサーのエディタ・スクラブが書き換えた値を、保存に混ぜず元へ戻す）──
    // Save / SaveToString / SerializeEntity / SerializeSubtree / SavePrefab の全部が、エンティティを 1 つ直列化するたびに
    // このフックを呼ぶ（SerializeEntityJson の入口）。ctx はそのまま渡る。nullptr で解除。
    // フックの中で構造（エンティティ / コンポーネントの追加削除）を変えないこと（値を戻すだけ）。
    using PreSerializeHook = void (*)(void* ctx, const entt::registry& reg);
    static void SetPreSerializeHook(PreSerializeHook fn, void* ctx);

    static bool Save(const Scene& scene, const std::string& filePath,
                     const std::string& assetsDir);
    static bool Load(Scene& scene, const std::string& filePath,
                     const std::string& assetsDir);
    // ── 段階ロード（docs/SCENE_LOAD_UNOPAK_DESIGN.md §4.3 S4）──
    // Load と同じ結果（シーン・タイミング・ログ・失敗時の LastLoadError）を、エンティティの生成を時間予算つきの塊に
    // 分けて得る。Load 自体は BeginLoad → LoadIncremental(無制限) の薄い包み。
    //
    //   auto job = SceneSerializer::BeginLoad(scene, path, assetsDir);   // 重い準備（下記）。Scene には触らない
    //   SceneSerializer::LoadProgress p;
    //   do { p = SceneSerializer::LoadIncremental(*job, 4.0); /* 1 回 4 ms 目安 */ } while (!p.done);
    //   if (!p.ok) ... SceneSerializer::LastLoadError() ...
    //
    // BeginLoad（同じスレッドで）: 復旧・読み出し・（.unoscene / エディタのキャッシュの復号）・JSON のパース・分割保存（.parts）の統合・
    //   v2 の展開・pak の先回り読みの開始まで。ここで失敗したら job は「終了済み・失敗」で返る（LoadIncremental が ok=false, done=true を返す）。
    //   Scene は変更しない（旧シーンはそのまま）。
    // LoadIncremental（BeginLoad と同じスレッド・同じ Scene で、1 つの job を最後まで呼ぶ）:
    //   初回に scene.Clear() とシーン単位の設定の復元、続けてエンティティを 1 体ずつ生成（モデル読み込み・prefab 展開・.inst の群を含む）。
    //   budgetMs（ミリ秒）を超えたら次の 1 体を始めずに戻る（最低 1 体は進める。budgetMs < 0 は無制限）。1 体の生成は途中で分けない。
    //   全部の生成が終わったら、親子（parentGuid 優先 → index）・guid 索引・サイクル切り離し・Trigger 参照の guid 昇格を行う
    //   （この仕上げは 1 回の呼び出しで一括。予算を超えていれば次の呼び出しになる）。最後に NavMesh のサイドカーとログ。
    //   job を途中で捨てたら Scene は「途中まで作られた状態」のまま（呼び出し側が Clear するか別シーンを読むこと）。
    //   ★生成の途中で Scene を触らない（エンティティの追加・削除・Undo）こと。created の対応表が崩れる。
    //   ★途中の Scene は「親子・guid 索引・Trigger 参照が未解決の作りかけ」。done になる（LoadProgress::simulationSafe が true になる）まで、
    //     シミュレーション（物理・Lua・アニメ・ネット・シーケンサー）・描画・エディタの操作・保存・Undo の積み上げは止めること。
    //     呼び出し側（シーン読み込みのパイプライン）が「読み込み中」の状態を持ち、その間は Scene を更新・描画しない。
    //   ★別の読み込み・新規シーン・Clear が間に入ると（Scene::Generation が変わる）次の LoadIncremental は中断して ok=false を返す。
    //     例外（std::exception / それ以外）も ok=false で終わらせる（Scene は作りかけのまま。呼び出し側が片づける）。
    //
    //   Load との違い（失敗時の挙動）: v2 の展開（InflateScene）は旧実装では scene.Clear() の後だったので、展開が値の不正で失敗すると
    //   「旧シーンが消えて空のまま失敗」だった。いまは展開を BeginLoad（Scene に触る前）に移したので、その失敗では旧シーンが残る。
    //   エンティティ生成の途中の失敗は従来どおり（その時点までの作りかけが残る）。
    class LoadJob;
    struct LoadJobDeleter { void operator()(LoadJob* p) const; };
    using LoadJobPtr = std::unique_ptr<LoadJob, LoadJobDeleter>;
    struct LoadProgress
    {
        bool   done = false;          // true なら以降の呼び出しは不要
        bool   ok = false;            // done のとき: Load の戻り値と同じ
        bool   simulationSafe = false; // done && ok のときだけ true。false の間は Scene をシミュレーション・描画・保存へ回さない
        size_t entitiesDone = 0;      // 生成済み（スキップされたものも数える）
        size_t entitiesTotal = 0;
        double spentMs = 0;           // この呼び出しで使った時間
        double totalMs = 0;           // BeginLoad からの累計（呼び出しの間の待ちは含めない）
    };
    static LoadJobPtr BeginLoad(Scene& scene, const std::string& filePath, const std::string& assetsDir);
    static LoadProgress LoadIncremental(LoadJob& job, double budgetMs);

    // 既存エンティティの Transform / Material を JSON から上書き（エンティティは作らない）
    static bool ApplyOverrides(Scene& scene, const std::string& filePath,
                               const std::string& assetsDir);

    // in-memory snapshot 用（Play→Stop 時のシーン復元に使用）
    // writeEntityIds=true: 各エンティティに一時フィールド "_eid"（entt の整数値）を書く。Play 用のスナップショット
    // 専用（W05-11）。保存ファイル（Save / SaveToStringV2）には出さない。
    static std::string SaveToString(const Scene& scene, const std::string& assetsDir,
                                    bool writeEntityIds = false);
    // ── 内部スナップショット（docs/SCENE_LOAD_UNOPAK_DESIGN.md §6.4）──
    // Play/Stop・Undo・コピー/ペースト・複製が使う「型付きバイナリ」の塊（BinaryArchive。先頭 "UNOA"）。
    // JSON の文字列化と構文解析を挟まない。LoadFromString / InstantiateEntity / InstantiateSubtree は
    // 先頭のマジックで自動判別するので、JSON 文字列もそのまま渡せる（ファイル形式は従来どおり JSON）。
    // シーン単位の設定ブロック（postProcess 等）だけは JSON の木のまま "settings" に入る。
    static std::string SnapshotScene(const Scene& scene, const std::string& assetsDir,
                                     bool writeEntityIds = false);
    static std::string SnapshotEntity(const Scene& scene, entt::entity e, const std::string& assetsDir);
    static std::string SnapshotSubtree(const Scene& scene, entt::entity root, const std::string& assetsDir);
    static bool IsBinarySnapshot(const std::string& s);
    // スナップショットを JSON のシーン文字列へ戻す（退避ファイルなど「人が読む / 従来形式で書く」用）。JSON ならそのまま返す。
    static std::string SnapshotAsJson(const std::string& s);

    // エディタのシーンキャッシュ（<プロジェクト>/.dx12/cache/scenes/<依存のハッシュ>.unoscene。§6.2）。
    // 既定は OFF（単体テスト・ツールがプロジェクトのフォルダへ書かないため）。エディタ（配布ゲームではない）が起動時に ON にする。
    // ON のとき Load は、ハッシュが合うキャッシュがあれば JSON のパース・分割保存の統合を飛ばして読み、無ければ作る。
    static void SetEditorSceneCacheEnabled(bool on);

    // 復元のオプション（W05-11）。preserveEntityIds=true なら "_eid" を持つエンティティを同じ id（版つき）で作り直す
    // （Undo の履歴が entt の id を握っているため）。作れなかったものがあれば idsPreserved=false（出力）。
    struct SceneLoadOptions
    {
        bool preserveEntityIds = false;
        bool idsPreserved = true;   // 出力: 全エンティティが元の id で復元できたか
    };
    static bool LoadFromString(Scene& scene, const std::string& jsonStr,
                               const std::string& assetsDir, SceneLoadOptions* opts = nullptr);

    // シーンファイル形式 v2（docs/SCENE_FORMAT_DESIGN.md）。Save が書くファイル本体と同じ文字列を返す
    // （既定値の省略・最短 float・1 行 1 体。version 2）。検証・テスト用。Play のスナップショットには使わない。
    static std::string SaveToStringV2(const Scene& scene, const std::string& assetsDir);

    // 凍結の既定値表（src/scene/scene_defaults_v2.json）の初期値を、既定構築したコンポーネントを実際の保存処理で
    // 直列化して作る。生成ツール専用（表は凍結データなので、普段は呼ばない・結果で表を自動更新しない）。
    static std::string BuildDefaultsTableV2Json();

    // ── シーンの分割保存（docs/SCENE_FORMAT_DESIGN.md §4.3）──
    // 直近の Save の概要（MCP の save_scene 応答・エディタの表示用）。
    struct SaveReport
    {
        std::string path;
        size_t entities = 0;
        bool   partitioned = false;   // 実際に cell ファイルへ分けて書いた
        float  cellSize = 0.0f;       // 設定値（0 = 分割しない）
        int    files = 0;             // セルファイルの数
        int    written = 0;           // 内容が変わって書いたファイル（foo.json 含む）
        int    unchanged = 0;         // 内容が同じなので触らなかったファイル
        int    removed = 0;           // 消したセルファイル
        size_t maxFileBytes = 0;
        size_t totalBytes = 0;
        double ms = 0;
    };
    static const SaveReport& LastSaveReport();
    // 直近の Load が失敗した理由（標準語。成功したら空）。壊れた・空・途中で切れたシーンを開いたときの案内に使う。
    static const std::string& LastLoadError();
    // 5,000 体以上のシーンを分割しないまま保存したとき（シーンごとに 1 回）呼ばれる。message は標準語。
    using SplitAdviceHook = void (*)(void* ctx, const std::string& message);
    static void SetSplitAdviceHook(SplitAdviceHook fn, void* ctx);

    // 単一エンティティの JSON 化（クリップボード/複製用。parent は含まない）
    static std::string SerializeEntity(const Scene& scene, entt::entity e,
                                       const std::string& assetsDir);
    // JSON からエンティティを既存シーンに追加生成（Clear しない）
    // 失敗時は entt::null を返す
    // keepGuid=true は「同じエンティティを作り直す」経路（Undo の復元 / Redo）専用。
    // ★false のままだと復元されたエンティティは EntityGuid を持たず、次の保存で新しい guid が
    //   振られる。そのエンティティを guid で指していた参照（Trigger の相手、Lua の entity
    //   プロパティ、NetworkIdentity）は全部ぶら下がりになり、名前一致へ静かに格下げされる
    //   （同名が居ると誤爆する）。複製/貼り付けは guid を振り直すのが正しいので既定は false。
    static entt::entity InstantiateEntity(Scene& scene, const std::string& jsonStr,
                                          const std::string& assetsDir,
                                          bool keepGuid = false);
    // 大量に作る間（群の展開・Undo の復元・サブツリーの貼り付け）だけ、名前の重複検査（"Box (1)" の連番付け）を
    // ハッシュ索引で O(1) にする。無いと 1 体作るたびにシーンの全名前を走査する＝作る数 × 体数の 2 乗
    // （10 万体の群を展開して 17 秒）。生きている間、この Scene へ作られた名前は索引へ足される
    // （同じスレッドだけ・入れ子は外側が持つ）。この間に別の経路で名前を変えない・作らない前提の道具。
    class NameIndexScope
    {
    public:
        explicit NameIndexScope(const Scene& scene);
        ~NameIndexScope();
        NameIndexScope(const NameIndexScope&) = delete;
        NameIndexScope& operator=(const NameIndexScope&) = delete;
    private:
        bool m_owner = false;
    };
    // ── アセット参照（assets 相対パス）の付け替え / 数え上げ ──
    //
    // アセットを移動・削除しても参照は追従しない、というのが長らくの状態だった。
    // 切れても実行時は「音が鳴らない」「UI が真っ白」と出るだけでエラーが無いので、
    // 気付かないまま壊れたシーンを保存できてしまう。
    //
    // ★対象は「いま開いているシーン」だけ。他のシーンファイルや .prefab の中は触らない
    //   （それらを直すにはアセット GUID が要る）。呼び出し側はその前提で結果を伝えること。
    //
    // oldRel がディレクトリの場合も想定して、前方一致 + 区切り境界で判定する
    // （"tex" が "textures/a.png" に誤爆しないように）。
    // 戻り値は書き換えた参照の数。
    static int RewriteAssetPathRefs(Scene& scene, const std::string& oldRel,
                                    const std::string& newRel);
    // rel を参照しているフィールドの数を数える（削除前の警告用）。
    // outWho に「エンティティ名: 種別」を最大 maxNames 件だけ積む。
    static int CountAssetPathRefs(const Scene& scene, const std::string& rel,
                                  std::vector<std::string>* outWho = nullptr,
                                  int maxNames = 8);

    // ── ディスク上のファイル内のアセット参照を一括で付け替える ──
    //
    // 上の RewriteAssetPathRefs は「いま開いているシーンのメモリ上の値」しか直さない。
    // 実際にはアセット参照は他のシーン・.prefab・.dxmat・.animfsm・.spranim・
    // .terrainlayers・.uianim にも入っていて、そちらは移動すると切れたままになる。
    //
    // どれも JSON なので、パースして**全文字列値**を走査し、oldRel と一致する
    // （またはディレクトリとして配下にある）ものだけを置き換える。
    // キー名を 30 箇所以上列挙する方式にしないのは、フィールドが増えるたびに
    // ここを更新し忘れて静かに漏れるため（実際 sceneWrite.ts の表がそれで腐っていた）。
    //
    // skipAbsPath は「メモリ側で処理済みなので触らないファイル」（＝開いているシーン）。
    struct AssetRefFileRewrite
    {
        int filesChanged = 0;
        int refsChanged  = 0;
        std::vector<std::string> files;   // assets 相対。最大 kMaxReportedFiles 件
        std::vector<std::string> failed;  // 読めなかった/書けなかったファイル
    };
    static constexpr int kMaxReportedFiles = 32;
    static AssetRefFileRewrite RewriteAssetPathRefsInFiles(const std::string& assetsDir,
                                                           const std::string& oldRel,
                                                           const std::string& newRel,
                                                           const std::string& skipAbsPath = {});

    // エンティティを全コンポーネント込みで複製（名前は重複しないよう連番付与）
    static entt::entity DuplicateEntity(Scene& scene, entt::entity src,
                                        const std::string& assetsDir);

    // リストから「先祖も含まれているエンティティ」を除いた最上位だけを返す。
    // サブツリー複製と併用しないと、親子両方を選択してコピーしたとき子が二重化する。
    static std::vector<entt::entity> TopmostRoots(const Scene& scene,
                                                  const std::vector<entt::entity>& entities);

    // サブツリー（src + 全子孫）を全コンポーネント込みで複製。root の親は元と同じ。
    // outAll に生成した全エンティティ（root 先頭）を返す（Undo 用）。
    static entt::entity DuplicateSubtree(Scene& scene, entt::entity src,
                                         const std::string& assetsDir,
                                         std::vector<entt::entity>* outAll = nullptr);

    // エンティティのモデル(modelPath)だけを差し替える。全コンポーネント・親子関係・
    // 名前を維持したまま JSON 経由で再生成するため entt::entity ID は変わる。
    // 失敗時（モデルロード失敗等）は entt::null を返し、元エンティティは無傷。
    // 注意: モデルロードを伴うため cmdList が有効なフレーム境界で呼ぶこと。
    static entt::entity SwapEntityModel(Scene& scene, entt::entity e,
                                        const std::string& newModelPath,
                                        const std::string& assetsDir);

    // --- Prefab / サブツリー（再利用テンプレート）---
    // root + 全子孫を 1 つの自己完結 JSON（parent はローカル index 参照）に直列化
    static std::string SerializeSubtree(const Scene& scene, entt::entity root,
                                        const std::string& assetsDir);
    // サブツリー JSON を既存シーンへ展開（Clear しない）。戻り値 = root。
    // outAll に生成した全エンティティ（root 先頭）を返す。
    // keepGuids=false（既定）… 展開は「別のエンティティ」を作る。複製 / 貼り付け /
    //   プレハブの新規配置がこれ。guid は捨てて次の保存で新しい値を振らせる。
    // keepGuids=true … **同じエンティティ**を作り直す。Undo の復元と、プレハブ適用の
    //   伝播（消してから作り直す）がこれ。guid を引き継がないと、参照が guid を向いた
    //   瞬間に Undo やプレハブ適用のたびに黙って参照が切れる。
    static entt::entity InstantiateSubtree(Scene& scene, const std::string& jsonStr,
                                           const std::string& assetsDir,
                                           std::vector<entt::entity>* outAll = nullptr,
                                           bool keepGuids = false);
    // root + 子孫を .prefab ファイルへ保存
    static bool SavePrefab(const Scene& scene, entt::entity root,
                           const std::string& filePath, const std::string& assetsDir);
    // .prefab ファイルを既存シーンへ生成。戻り値 = root（失敗時 entt::null）。
    // 生成した root には PrefabLink（元 .prefab への紐付け）が自動で付く＝以後 Apply/Revert 可能。
    static entt::entity InstantiatePrefab(Scene& scene, const std::string& filePath,
                                          const std::string& assetsDir,
                                          std::vector<entt::entity>* outAll = nullptr);

    // --- プレハブのリンク維持（Unity の Apply / Revert / オーバーライド表示 相当）---

    // インスタンスと元 .prefab の差分1件。
    struct PrefabOverride
    {
        int         entityIndex = 0;   // サブツリー BFS 順のインデックス（0 = ルート）
        std::string entityName;
        std::string component;         // JSON キー（例 "uiRect"）。構造差なら "(構成)"
        std::string field;             // フィールド名。コンポーネント丸ごとの増減なら "(追加)"/"(削除)"
    };

    // root（PrefabLink 必須）と元 .prefab を比べて変更点を列挙する。
    // 名前は展開時に連番が付くので比較対象から外す（毎回全インスタンスが差分扱いになるため）。
    // PrefabLink 自身も比較しない。プレハブが読めない場合は false。
    static bool ComputePrefabOverrides(const Scene& scene, entt::entity root,
                                       const std::string& assetsDir,
                                       std::vector<PrefabOverride>& out);

    // インスタンスの現在の姿を元 .prefab へ書き戻し（Apply）、同じ .prefab から作った
    // 他のインスタンスへも配る。配るときは 3-way マージなので、各インスタンスの手直し
    // （置いた位置、差し替えたマテリアル、手で足した子）は残る。
    // 書き込む前の .prefab が base として要るので、この 2 つは 1 回の呼び出しにまとめてある。
    // PrefabLink は .prefab へ書き出さない。outPropagated に配った個数を返す。
    // 作り直しなので他インスタンスの entity ID は変わる（name / guid は維持）。
    static bool ApplyPrefabInstance(Scene& scene, entt::entity root,
                                    const std::string& assetsDir,
                                    int* outPropagated = nullptr);

    // インスタンスを元 .prefab の状態へ戻す（Revert）。作り直しなので entity ID は変わる。
    // 外部親（サブツリーの外側にいる親）だけは維持する（戻した拍子に階層から飛び出さないため）。
    // 戻り値 = 新しい root（失敗時 entt::null。この場合は元のインスタンスが無傷で残る）。
    static entt::entity RevertPrefabInstance(Scene& scene, entt::entity root,
                                             const std::string& assetsDir);

    // sourcePath が一致する他のインスタンスを全部 Revert する。
    // ★上書き（位置調整など）は消える。.prefab を外部で直接編集したときの手動リセット用。
    //   通常の「直して配る」は ApplyPrefabInstance を使うこと（上書きが残る）。
    // except は起点のインスタンス自身（自分は作り直さない）。戻り値 = 更新した個数。
    static int RefreshPrefabInstances(Scene& scene, const std::string& sourcePath,
                                      const std::string& assetsDir, entt::entity except);
};

} // namespace dx12e
