import { type ComponentType, StrictMode, useEffect, useState, useSyncExternalStore } from "react";
import { createRoot } from "react-dom/client";
import {
  ApiError, type Me, type Permission, loggedIn, login, logout, useData, whenLoggedOut,
} from "./api";
import { type Text, t } from "./i18n";
import { Accounts } from "./pages/accounts";
import { Bots } from "./pages/bots";
import { Audit } from "./pages/audit";
import { Bans } from "./pages/bans";
import { Channels } from "./pages/channels";
import { Groups } from "./pages/groups";
import { MyAccount } from "./pages/me";
import { Overview } from "./pages/overview";
import { Rules } from "./pages/rules";
import { Server } from "./pages/server";
import { CodeInput, ErrorNote, Field, Loaded, textOf, useAction } from "./ui";
import "./style.css";

/// Pages with their address, and the permissions of which one is needed to see them.
const pages: Record<string, { title: Text; needs: Permission[]; page: ComponentType<{ me: Me }> }> = {
  overview: { title: "Overview", needs: [], page: Overview },
  server: {
    title: "Server",
    needs: ["manage_channels", "move_users", "kick", "ban", "mute_users", "manage_server"],
    page: Server,
  },
  accounts: { title: "Accounts", needs: ["manage_accounts", "manage_permissions"], page: Accounts },
  bots: { title: "Bots", needs: ["manage_accounts", "manage_permissions"], page: Bots },
  groups: { title: "Groups", needs: ["manage_permissions"], page: Groups },
  channels: { title: "Channels", needs: ["manage_channels", "manage_permissions"], page: Channels },
  permissions: { title: "Permissions", needs: ["manage_permissions"], page: Rules },
  bans: { title: "Bans", needs: ["ban"], page: Bans },
  audit: { title: "Audit log", needs: ["view_audit_log"], page: Audit },
  me: { title: "My account", needs: [], page: MyAccount },
};

function useHash() {
  return useSyncExternalStore(
    (changed) => {
      addEventListener("hashchange", changed);
      return () => removeEventListener("hashchange", changed);
    },
    () => location.hash.slice(1),
  );
}

function Title({ text }: { text: string }) {
  useEffect(() => {
    document.title = text;
    return () => {
      document.title = "OpenSpeak";
    };
  }, [text]);
  return null;
}

function Login(props: { notice?: string; onLogin: () => void }) {
  const { busy, error, run } = useAction();
  // Asked for after the password, for accounts with an authenticator app.
  const [needsCode, setNeedsCode] = useState(false);
  const local = ["localhost", "127.0.0.1", "[::1]"].includes(location.hostname);
  return (
    <main className="login">
      <h1>OpenSpeak</h1>
      <p className="quiet">
        {t("The voice server's administration. Log in with an account that has a password.")}
      </p>
      {props.notice && <p role="status">{props.notice}</p>}
      {location.protocol !== "https:" && !local && (
        <p className="warning">
          {t("This connection is not encrypted. Others on the network can read your password.")}
        </p>
      )}
      <form
        onSubmit={(event) => {
          event.preventDefault();
          const form = new FormData(event.currentTarget);
          void run(async () => {
            try {
              await login(textOf(form, "name"), textOf(form, "password"),
                needsCode ? textOf(form, "code") : undefined);
            } catch (e) {
              if (e instanceof ApiError && e.code === "two_factor_required") {
                setNeedsCode(true);
                return;
              }
              throw e;
            }
            props.onLogin();
          });
        }}
      >
        <Field label={t("Account")}>
          {(a) => (
            <input {...a} name="name" required autoFocus autoComplete="username"
              // Another account may need no code.
              onChange={() => setNeedsCode(false)} />
          )}
        </Field>
        <Field label={t("Password")}>
          {(a) => (
            <input {...a} name="password" type="password" required autoComplete="current-password" />
          )}
        </Field>
        {needsCode && (
          <Field label={t("Code from the authenticator app")}>
            {(a) => <CodeInput {...a} autoFocus />}
          </Field>
        )}
        <ErrorNote>{error}</ErrorNote>
        <button className="primary" disabled={busy}>
          {t("Log in")}
        </button>
      </form>
    </main>
  );
}

function Administration() {
  const hash = useHash();
  // Repeated, as permissions can change while the page is open.
  const me = useData<Me>("/me", 15);
  return (
    <Loaded from={me}>
      {(me) => {
        const visible = Object.entries(pages).filter(
          ([, { needs }]) => !needs.length || needs.some((p) => me.permissions.includes(p) ||
            // Also for whoever only looks after some of the channels.
            (p === "manage_channels" && me.channels.some((c) => c.permissions.includes(p)))),
        );
        const [current, { title, page: Page }] =
          visible.find(([name]) => name === hash) ?? visible[0]!;
        return (
          <div className="frame">
            <Title text={`${t(title)} – OpenSpeak`} />
            <aside>
              <p className="brand">OpenSpeak</p>
              <nav aria-label={t("Sections")}>
                {visible.map(([name, { title }]) => (
                  <a key={name} href={`#${name}`} aria-current={name === current ? "page" : undefined}>
                    {t(title)}
                  </a>
                ))}
              </nav>
              <div className="who">
                <span>{me.name}</span>
                <button onClick={() => void logout()}>{t("Log out")}</button>
              </div>
            </aside>
            <main>
              <Page key={current} me={me} />
            </main>
          </div>
        );
      }}
    </Loaded>
  );
}

function App() {
  const [inside, setInside] = useState(loggedIn);
  const [notice, setNotice] = useState<string>();
  useEffect(() => {
    whenLoggedOut(() => setInside(false));
    const changed = () => setNotice(t("Your password has been changed. Log in again."));
    const restored = () => setNotice(t("The backup has been restored. Log in again."));
    const on = () => setNotice(t("The authenticator app is set up. Log in again, with the next code from it."));
    const off = () => setNotice(t("The authenticator app is turned off. Log in again."));
    const events: [string, () => void][] = [
      ["password-changed", changed], ["restored", restored], ["two-factor-on", on], ["two-factor-off", off],
    ];
    for (const [name, handler] of events) addEventListener(name, handler);
    return () => {
      for (const [name, handler] of events) removeEventListener(name, handler);
    };
  }, []);
  if (inside) return <Administration />;
  return (
    <Login
      notice={notice}
      onLogin={() => {
        setNotice(undefined);
        setInside(true);
      }}
    />
  );
}

createRoot(document.getElementById("root")!).render(
  <StrictMode>
    <App />
  </StrictMode>,
);
