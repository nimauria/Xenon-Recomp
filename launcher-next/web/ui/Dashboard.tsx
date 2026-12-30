import { t, tText, language } from "../localization";
import type { Game } from "../../contracts/launcher";
import { playtime, activityTime } from "../activity";
import { continueCandidate, greetingKey, statusRows } from "../dashboard";
import { isActiveJob } from "../jobs";
import { gamePolicy } from "../policies";
import { jobTone, sessionTone } from "../status";
import { CoverImage } from "./CoverImage";
import { Flourish } from "./Filigree";
import { HomeAttention } from "./HomeAttention";
import { Glyph, Signal } from "./Signal";
import { Empty, useLauncher } from "./context";

function timestamp(value: string) {
  const date = new Date(/^\d+$/.test(value) ? Number(value) : value);
  return Number.isNaN(date.getTime())
    ? tText("Time unavailable")
    : date.toLocaleString(language());
}
function Continue({ game }: { game: Game }) {
  const { state, busy, action, openGame } = useLauncher();
  const policy = gamePolicy(state, game, busy);
  return (
    <section className="continue" aria-label={t("home.continue")}>
      <CoverImage
        source={game.tileArt}
        label={game.title}
        className="continue-cover"
        x={game.tileArtFocalX}
        y={game.tileArtFocalY}
      />
      <div className="continue-copy">
        <p className="eyebrow">{t("home.continue")}</p>
        <h3>{game.title}</h3>
        <p>
          {t("home.continue.lastPlayed", {
            time: timestamp(game.lastPlayed!),
          })}
          {game.totalPlayTimeMs
            ? ` · ${t("home.continue.playtime", { playtime: playtime(game.totalPlayTimeMs) })}`
            : ""}
        </p>
        <div className="actions">
          <button
            className="primary"
            disabled={!policy.launch}
            onClick={() => void action("session.launch", { gameId: game.id })}
          >
            {state.session?.fixture
              ? t("ui.e8ac9fd53af2")
              : t("ui.436e61016e26")}
          </button>
          <button onClick={() => openGame(game.id)}>
            {t("ui.2af017ecdd5f")}
          </button>
        </div>
        {!policy.launch && !busy && (
          <small>{t("home.continue.unavailable")}</small>
        )}
      </div>
    </section>
  );
}
function HomeShelf({ title, games }: { title: string; games: Game[] }) {
  const { openGame } = useLauncher();
  if (!games.length) return null;
  return (
    <section className="home-shelf" aria-label={title}>
      <h2 className="section-title">{title}</h2>
      <div className="home-games">
        {games.slice(0, 6).map((game) => (
          <button
            key={game.id}
            aria-label={t("ui.1c0d337c73ef", { arg0: game.title })}
            onClick={() => openGame(game.id)}
          >
            <CoverImage
              source={game.tileArt}
              label={game.title}
              className="home-cover"
              x={game.tileArtFocalX}
              y={game.tileArtFocalY}
            />
            <strong>{game.title}</strong>
            <small>{game.module}</small>
          </button>
        ))}
      </div>
    </section>
  );
}
function LauncherStatus() {
  const { state, navigate } = useLauncher();
  const active = state.jobs?.filter(isActiveJob) ?? [];
  return (
    <section className="card home-status" aria-label={t("home.status")}>
      <h2 className="section-title">{t("home.status")}</h2>
      <dl className="status-list">
        {statusRows(state).map((row) => (
          <div key={row.id} data-status={row.id}>
            <dt>{t(row.label)}</dt>
            <dd>
              <Signal tone={row.tone}>
                {t(row.value, { count: row.count })}
              </Signal>
            </dd>
          </div>
        ))}
      </dl>
      {active.slice(0, 3).map((job) => (
        <div className="status-job operation" key={job.id}>
          <span>
            <Glyph tone={jobTone(job.state)} /> {job.title}
          </span>
          <progress
            aria-label={t("ui.19d06be137b1", { arg0: job.title })}
            max={100}
            value={job.progress}
          />
        </div>
      ))}
      <div className="actions">
        {active.length > 0 && (
          <button onClick={() => navigate("Downloads")}>
            {t("ui.882559b2cc39")}
            {active.length})
          </button>
        )}
        <button onClick={() => navigate("Settings", "runtime")}>
          {t("home.status.runtimeSettings")}
        </button>
      </div>
    </section>
  );
}
export function Activity() {
  const { state, action, busy, navigate, openGame, query } = useLauncher();
  const games = state.games.filter((game) =>
    game.title.toLowerCase().includes(query.toLowerCase()),
  );
  const recent = [...games].sort(
    (a, b) => activityTime(b.addedAt) - activityTime(a.addedAt),
  );
  const sessions =
    state.history
      ?.filter((row) => row.title.toLowerCase().includes(query.toLowerCase()))
      .slice(-10)
      .reverse() ?? [];
  const next = continueCandidate(games);
  return (
    <div className="dashboard">
      <section
        className={next ? "card hero hero-with-continue" : "card hero"}
        aria-label={t("ui.d4b1ea5708dd")}
      >
        <div className="hero-copy">
          <p className="eyebrow">{t(greetingKey(new Date().getHours()))}</p>
          <h2 className="display">
            {state.profiles.find((p) => p.id === state.activeProfileId)?.name}
          </h2>
          <Flourish />
          <p>
            {state.games.length}
            {t("ui.6eaa379fc351")}
            {state.modules?.length ?? 0} {t("ui.d987c944efef")}
          </p>
          <div className="actions">
            <button className="primary" onClick={() => navigate("Library")}>
              {t("ui.fef7a7574831")}
            </button>
            <button onClick={() => navigate("Discover")}>
              {tText("Discover")}
            </button>
          </div>
        </div>
        {next && <Continue game={next} />}
      </section>
      <div className="home-stats" aria-label={t("ui.488f8fd876f1")}>
        <button onClick={() => navigate("Library")}>
          <strong>{state.games.length}</strong>
          <span>{t("ui.d9dae78103ad")}</span>
        </button>
        <button onClick={() => navigate("Modules")}>
          <strong>
            {state.modules?.filter((module) => module.enabled).length ?? 0} /{" "}
            {state.modules?.length ?? 0}
          </strong>
          <span>{t("ui.6290987e224c")}</span>
        </button>
        <button onClick={() => navigate("Captures")}>
          <strong>{state.captures?.length ?? 0}</strong>
          <span>{t("ui.502d75c486cf")}</span>
        </button>
        <div>
          <strong>{state.history?.length ?? 0}</strong>
          <span>{t("ui.53682f6b1ec0")}</span>
        </div>
        <div>
          <strong>{playtime(state.activitySummary?.totalPlayTimeMs)}</strong>
          <span>{t("ui.d6ae27bdce58")}</span>
        </div>
        <div>
          <strong>{state.activitySummary?.playCount ?? 0}</strong>
          <span>{t("ui.c6bae554de5a")}</span>
        </div>
      </div>
      <div className="overview-columns">
        <div className="overview-main">
          <HomeAttention />
          <HomeShelf
            title={t("ui.d97d51d37092")}
            games={games.filter((game) => game.favorite)}
          />
          {(state.activitySummary?.fixturePlayCount ?? 0) > 0 && (
            <p>
              {t("ui.e00c279e9ad1")}
              {state.activitySummary?.fixturePlayCount}
              {t("ui.35f9cf5b49b3")}{" "}
              {playtime(state.activitySummary?.fixturePlayTimeMs)}
              {t("ui.fe3ab6a068f4")}
            </p>
          )}
          <HomeShelf
            title={t("ui.452ec9f553a3")}
            games={games
              .filter((game) => Boolean(game.lastPlayed))
              .sort(
                (a, b) =>
                  activityTime(b.lastPlayed) - activityTime(a.lastPlayed),
              )}
          />
          <HomeShelf title={t("ui.96ec5d338ae3")} games={recent} />
        </div>
        <div className="overview-side">
          <LauncherStatus />
          <section
            className="card home-sessions"
            aria-label={t("ui.8c4f3d130762")}
          >
            <div className="heading">
              <h2 className="section-title">{t("ui.8c4f3d130762")}</h2>
              <button
                disabled={busy || !state.history?.length}
                onClick={() => {
                  if (window.confirm(t("ui.74efbc0d7e37")))
                    void action("history.clear");
                }}
              >
                {t("ui.496121494e4a")}
              </button>
            </div>
            {!sessions.length ? (
              <Empty title={t("ui.f502267deff4")}>
                {query ? t("ui.9a046b61c29f") : t("ui.9fc9a9766f3f")}
              </Empty>
            ) : (
              <ol className="session-list">
                {sessions.map((h) => (
                  <li key={h.id}>
                    <h3>
                      {h.title}
                      {h.fixture && (
                        <span className="badge">{t("ui.4a53f8e990f6")}</span>
                      )}
                    </h3>
                    <p>
                      <Signal tone={sessionTone(h.state)}>
                        {tText(h.state)}
                      </Signal>
                      <span>
                        {timestamp(h.time)} · {playtime(h.durationMs)}
                      </span>
                    </p>
                    {h.gameId &&
                      state.games.some((game) => game.id === h.gameId) && (
                        <button onClick={() => openGame(h.gameId!)}>
                          {t("ui.2af017ecdd5f")}
                        </button>
                      )}
                  </li>
                ))}
              </ol>
            )}
          </section>
        </div>
      </div>
    </div>
  );
}
