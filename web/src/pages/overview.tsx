import { type Status, useData } from "../api";
import { indent, nested } from "../channels";
import { durationText, locale, t } from "../i18n";
import { Loaded, Page } from "../ui";
import { Load } from "./load";

export function Overview() {
  const status = useData<Status>("/status", 3);
  return (
    <Loaded from={status}>
      {(status) => (
        <Page title={status.name}>
          <dl className="facts">
            <div>
              <dt>{t("People online")}</dt>
              <dd>{t("{count} of {max}", { count: status.users.length, max: status.max_users })}</dd>
            </div>
            <div>
              <dt>{t("Running for")}</dt>
              <dd>{durationText(status.uptime)}</dd>
            </div>
            <div
              title={t("Longest time the server needed to pass on a voice packet since it started")}
            >
              <dt>{t("Slowest voice packet")}</dt>
              <dd>
                {status.slowest_forward_micros
                  ? `${(status.slowest_forward_micros / 1000).toLocaleString(locale, { maximumFractionDigits: 2 })} ms`
                  : "–"}
              </dd>
            </div>
            <div>
              <dt>{t("Version")}</dt>
              <dd>{status.version}</dd>
            </div>
          </dl>
          <Load />
          <h2>{t("Channels")}</h2>
          <ul className="channels">
            {nested(status.channels).map(({ channel, depth }) => {
              const users = status.users.filter((u) => u.channel_id === channel.id);
              return (
                <li key={channel.id} className="nested" style={indent(depth)}>
                  <h2>
                    {channel.name}
                    {channel.temporary && <span className="tag">{t("temporary")}</span>}
                  </h2>
                  {users.length === 0 && <p className="quiet">{t("Nobody is here")}</p>}
                  <ul>
                    {users.map((user) => (
                      <li key={user.session_id}>
                        {user.nickname}
                        {user.account_id === null && <span className="tag">{t("guest")}</span>}
                        {(user.deafened || user.muted) && (
                          <span className="tag">
                            {user.deafened ? t("sound off") : t("microphone off")}
                          </span>
                        )}
                      </li>
                    ))}
                  </ul>
                </li>
              );
            })}
          </ul>
        </Page>
      )}
    </Loaded>
  );
}
