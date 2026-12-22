import { useEffect, useRef, useState } from "react";
import { type Account, type Group, type Me, call, useData } from "../api";
import { t } from "../i18n";
import { Dialog, ErrorNote, Loaded, NameField, Page, textOf, useAction, useDialog } from "../ui";
import { GroupChoice, GroupsDialog, chosenGroups } from "./accounts";

/// Shows a key once: the server keeps only a fingerprint of it.
function KeyDialog(props: { name: string; secret: string; onClose: () => void }) {
  const dialog = useRef<HTMLDialogElement>(null);
  const [copied, setCopied] = useState(false);
  useEffect(() => dialog.current?.showModal(), []);
  return (
    <dialog ref={dialog} onClose={props.onClose} aria-labelledby="bot-key-title">
      <h2 id="bot-key-title">{t("Key of {name}", { name: props.name })}</h2>
      <p>{t("Copy it now: it is shown only this once. The bot logs in with it instead of a password.")}</p>
      <input className="key" readOnly value={props.secret} aria-label={t("Key")}
        onFocus={(e) => e.currentTarget.select()} />
      <div className="buttons">
        <button type="button" onClick={() =>
          void navigator.clipboard?.writeText(props.secret).then(() => setCopied(true))}>
          {copied ? t("Copied") : t("Copy")}
        </button>
        <button type="button" className="primary" onClick={() => dialog.current?.close()}>
          {t("Done")}
        </button>
      </div>
    </dialog>
  );
}

export function Bots({ me }: { me: Me }) {
  const accounts = useData<Account[]>("/accounts");
  const groups = useData<Group[]>("/groups");
  const { open, show, close } = useDialog();
  const [key, setKey] = useState<{ name: string; secret: string }>();
  const { busy, error, run } = useAction();
  const mayManage = me.permissions.includes("manage_accounts");
  const mayGroup = me.permissions.includes("manage_permissions");
  const { reload } = accounts;

  const create = () =>
    show(
      <Dialog
        title={t("New bot")}
        action={t("Create")}
        onClose={close}
        onSubmit={async (form) => {
          const name = textOf(form, "name").trim();
          const { key } = await call<{ key: string }>("POST", "/bots", {
            name,
            groups: chosenGroups(form),
          });
          setKey({ name, secret: key });
          reload();
        }}
      >
        <NameField />
        {mayGroup && <GroupChoice groups={groups.data ?? []} chosen={[]} />}
      </Dialog>,
    );

  const renew = (bot: Account) =>
    show(
      <Dialog
        title={t("New key for {name}?", { name: bot.name })}
        action={t("New key")}
        onClose={close}
        onSubmit={async () => {
          const { key } = await call<{ key: string }>("POST", `/bots/${bot.id}/key`);
          setKey({ name: bot.name, secret: key });
        }}
      >
        <p>{t("The old key stops working at once, and the bot is disconnected.")}</p>
      </Dialog>,
    );

  const remove = (bot: Account) =>
    show(
      <Dialog
        title={t("Delete the bot {name}?", { name: bot.name })}
        action={t("Delete")}
        danger
        onClose={close}
        onSubmit={async () => {
          await call("DELETE", `/accounts/${bot.id}`);
          reload();
        }}
      >
        <p>{t("Its key and permissions are lost.")}</p>
      </Dialog>,
    );

  const toggle = (bot: Account) =>
    run(async () => {
      await call("PATCH", `/accounts/${bot.id}`, { disabled: !bot.disabled });
      reload();
    });

  return (
    <Page
      title={t("Bots")}
      action={
        mayManage && (
          <button className="primary" onClick={create}>
            {t("New bot")}
          </button>
        )
      }
    >
      {open}
      {key && <KeyDialog {...key} onClose={() => setKey(undefined)} />}
      <p className="quiet">
        {t("Bots are programs that join like people. They have the permissions of their groups.")}
      </p>
      <ErrorNote>{error ?? groups.error}</ErrorNote>
      <Loaded from={accounts}>
        {(accounts) => {
          const bots = accounts.filter((a) => a.bot).sort((a, b) => a.name.localeCompare(b.name));
          const names = new Map(groups.data?.map((g) => [g.id, g.name]));
          if (bots.length === 0) return <p className="quiet">{t("No bots yet.")}</p>;
          return (
            <div className="scroll">
              <table>
                <thead>
                  <tr>
                    <th>{t("Name")}</th>
                    <th>{t("Groups")}</th>
                    <th>{t("Status")}</th>
                    <th>{t("Actions")}</th>
                  </tr>
                </thead>
                <tbody>
                  {bots.map((bot) => (
                    <tr key={bot.id}>
                      <th scope="row">{bot.name}</th>
                      <td>{bot.groups.map((id) => names.get(id)).join(", ")}</td>
                      <td>{bot.disabled ? t("Disabled") : t("Active")}</td>
                      <td className="actions">
                        {mayGroup && (
                          <button disabled={!groups.data} onClick={() => show(
                            <GroupsDialog account={bot} groups={groups.data ?? []} onClose={close}
                              onChanged={() => {
                                reload();
                                groups.reload();
                              }} />,
                          )}>
                            {t("Change groups")}
                          </button>
                        )}
                        {mayManage && (
                          <>
                            <button onClick={() => renew(bot)}>{t("New key")}</button>
                            <button disabled={busy} onClick={() => void toggle(bot)}>
                              {bot.disabled ? t("Enable") : t("Disable")}
                            </button>
                            <button onClick={() => remove(bot)}>{t("Delete")}</button>
                          </>
                        )}
                      </td>
                    </tr>
                  ))}
                </tbody>
              </table>
            </div>
          );
        }}
      </Loaded>
    </Page>
  );
}
