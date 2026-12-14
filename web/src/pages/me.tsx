import { type Me, call, forgetLogin } from "../api";
import { t } from "../i18n";
import { ErrorNote, Field, Page, textOf, useAction } from "../ui";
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
