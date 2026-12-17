import { type SubmitEvent, useState } from "react";
import { type Me, type TwoFactorSetup, call, forgetLogin } from "../api";
import { t } from "../i18n";
import { CodeInput, ErrorNote, Field, Page, QrCode, textOf, useAction } from "../ui";
import { permissionTexts } from "./rules";

export function MyAccount({ me }: { me: Me }) {
  const { busy, error, run } = useAction();
  return (
    <Page title={me.name}>
      <h2>{t("Change password")}</h2>
      <form
        className="narrow"
        onSubmit={(event) => {
          event.preventDefault();
          const form = new FormData(event.currentTarget);
          void run(async () => {
            const password = textOf(form, "password");
            if (password !== textOf(form, "again"))
              throw new Error(t("The new passwords are different."));
            await call("PUT", "/me/password", { old_password: textOf(form, "old"), password });
            dispatchEvent(new Event("password-changed"));
            forgetLogin();
          });
        }}
      >
        <input type="text" name="username" autoComplete="username" value={me.name} readOnly hidden />
        <Field label={t("Current password")}>
          {(a) => <input {...a} name="old" type="password" required autoComplete="current-password" />}
        </Field>
        <Field label={t("New password")} hint={t("At least 8 characters.")}>
          {(a) => (
            <input {...a} name="password" type="password" required minLength={8}
              autoComplete="new-password" />
          )}
        </Field>
        <Field label={t("Repeat new password")}>
          {(a) => <input {...a} name="again" type="password" required autoComplete="new-password" />}
        </Field>
        <ErrorNote>{error}</ErrorNote>
        <button className="primary" disabled={busy}>
          {t("Change password")}
        </button>
      </form>
      <TwoFactor me={me} />
      <h2>{t("What you may do")}</h2>
      <p className="quiet">{t("This applies to the whole server. Single channels can differ.")}</p>
      <ul>
        {me.permissions.map((p) => (
          <li key={p}>{t(permissionTexts[p])}</li>
        ))}
      </ul>
    </Page>
  );
}

/// The secret in groups of four, as the apps show it.
const grouped = (secret: string) => secret.match(/.{1,4}/g)?.join(" ") ?? secret;

/// A code from an authenticator app as a second step when logging in to this page.
function TwoFactor({ me }: { me: Me }) {
  const { busy, error, run } = useAction();
  const [setup, setSetup] = useState<TwoFactorSetup>();
  const password = (
    <Field label={t("Current password")}>
      {(a) => <input {...a} name="password" type="password" required autoComplete="current-password" />}
    </Field>
  );
  const code = <Field label={t("Code from the app")}>{(a) => <CodeInput {...a} />}</Field>;
  const submit = (event: SubmitEvent<HTMLFormElement>, action: (form: FormData) => Promise<void>) => {
    event.preventDefault();
    const form = new FormData(event.currentTarget);
    void run(() => action(form));
  };

  if (me.two_factor)
    return (
      <>
        <h2>{t("Authenticator app")}</h2>
        <p>{t("On: logging in here needs a code from your app after the password.")}</p>
        <form className="narrow" onSubmit={(event) => submit(event, async (form) => {
          await call("DELETE", "/me/two-factor", {
            password: textOf(form, "password"),
            code: textOf(form, "code"),
          });
          dispatchEvent(new Event("two-factor-off"));
          forgetLogin();
        })}>
          <input type="text" name="username" autoComplete="username" value={me.name} readOnly hidden />
          {password}
          {code}
          <ErrorNote>{error}</ErrorNote>
          <button className="danger" disabled={busy}>{t("Turn off")}</button>
        </form>
      </>
    );

  return (
    <>
      <h2>{t("Authenticator app")}</h2>
      <p className="quiet">
        {t("Off. With an app such as Aegis, Google Authenticator or Microsoft Authenticator, logging in here also needs a code that changes every 30 seconds. A stolen password is then not enough.")}
      </p>
      {!setup ? (
        <>
          <ErrorNote>{error}</ErrorNote>
          <button className="primary" disabled={busy} onClick={() => void run(async () => {
            setSetup(await call<TwoFactorSetup>("POST", "/me/two-factor"));
          })}>
            {t("Set up")}
          </button>
        </>
      ) : (
        <form className="narrow" onSubmit={(event) => submit(event, async (form) => {
          await call("PUT", "/me/two-factor", {
            password: textOf(form, "password"),
            secret: setup.secret,
            code: textOf(form, "code"),
          });
          dispatchEvent(new Event("two-factor-on"));
          forgetLogin();
        })}>
          <p>{t("1. Scan the code with the app.")}</p>
          <QrCode rows={setup.qr} label={t("QR code for the authenticator app")} />
          <p className="hint">
            {t("Or type in this key:")} <span className="secret">{grouped(setup.secret)}</span>
          </p>
          <p>{t("2. Enter the code the app shows now, and your password.")}</p>
          <input type="text" name="username" autoComplete="username" value={me.name} readOnly hidden />
          {code}
          {password}
          <ErrorNote>{error}</ErrorNote>
          <div className="buttons">
            <button type="button" onClick={() => setSetup(undefined)}>{t("Cancel")}</button>
            <button className="primary" disabled={busy}>{t("Turn on")}</button>
          </div>
        </form>
      )}
    </>
  );
}
