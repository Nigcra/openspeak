import { useState } from "react";
import { type Account, type Group, type Me, call, useData } from "../api";
import { t } from "../i18n";
import { Dialog, ErrorNote, Field, Loaded, NameField, Page, textOf, useAction, useDialog } from "../ui";

export function Durations(attributes: { id: string }) {
  return (
    <select {...attributes} name="minutes" defaultValue="1440">
      <option value="60">{t("1 hour")}</option>
      <option value="1440">{t("1 day")}</option>
      <option value="10080">{t("1 week")}</option>
      <option value="">{t("Forever")}</option>
    </select>
  );
}

export function GroupChoice(props: { groups: Group[]; chosen: number[] }) {
  return (
    <fieldset>
      <legend>{t("Groups")}</legend>
      {props.groups.map((group) => (
        <label key={group.id} className="check">
          <input type="checkbox" name="group" value={group.id}
            defaultChecked={props.chosen.includes(group.id)} />
          {group.name}
        </label>
      ))}
    </fieldset>
  );
}
export const chosenGroups = (form: FormData) => form.getAll("group").map(Number);

/// Changes the groups of a person or a bot.
export function GroupsDialog(props: {
  account: Account;
  groups: Group[];
  onClose: () => void;
  onChanged: () => void;
}) {
  const { account } = props;
  return (
    <Dialog
      title={t("Groups of {name}", { name: account.name })}
      action={t("Save")}
      onClose={props.onClose}
      onSubmit={async (form) => {
        const chosen = chosenGroups(form);
        const path = (id: number) => `/accounts/${account.id}/groups/${id}`;
        try {
          // Joining first: moving the last administrator to another group then works.
          for (const id of chosen.filter((id) => !account.groups.includes(id)))
            await call("PUT", path(id));
          for (const id of account.groups.filter((id) => !chosen.includes(id)))
            await call("DELETE", path(id));
        } finally {
          props.onChanged(); // Some changes may have worked.
        }
      }}
    >
      <GroupChoice groups={props.groups} chosen={account.groups} />
    </Dialog>
  );
}

export function Accounts({ me }: { me: Me }) {
  const accounts = useData<Account[]>("/accounts");
  const groups = useData<Group[]>("/groups");
  const [filter, setFilter] = useState("");
  const { open, show, close } = useDialog();
  const { busy, error, run } = useAction();
  const mayManage = me.permissions.includes("manage_accounts");
  const mayGroup = me.permissions.includes("manage_permissions");
  const mayBan = me.permissions.includes("ban");
  const { reload } = accounts;

  const create = () =>
    show(
      <Dialog
        title={t("New account")}
        action={t("Create")}
        onClose={close}
        onSubmit={async (form) => {
          await call("POST", "/accounts", {
            name: textOf(form, "name").trim(),
            password: textOf(form, "password"),
            groups: chosenGroups(form),
          });
          reload();
        }}
      >
        <NameField />
        <Field label={t("Password")}
          hint={t("At least 8 characters. Pass it on, and let the person change it here.")}>
          {(a) => <input {...a} name="password" required minLength={8} autoComplete="off" />}
        </Field>
        {mayGroup && <GroupChoice groups={groups.data ?? []} chosen={[]} />}
      </Dialog>,
    );

  const changeGroups = (account: Account) =>
    show(<GroupsDialog account={account} groups={groups.data ?? []} onClose={close} onChanged={reload} />);

  const resetPassword = (account: Account) =>
    show(
      <Dialog
        title={t("New password for {name}", { name: account.name })}
        action={t("Save")}
        onClose={close}
        onSubmit={(form) =>
          call("PATCH", `/accounts/${account.id}`, { password: textOf(form, "password") })
        }
      >
        <p>{t("Anybody logged in to this page with the account is logged out.")}</p>
        <Field label={t("New password")}
          hint={t("At least 8 characters. Pass it on, and let the person change it here.")}>
          {(a) => <input {...a} name="password" required minLength={8} autoFocus autoComplete="off" />}
        </Field>
      </Dialog>,
    );

  const ban = (account: Account) =>
    show(
      <Dialog
        title={t("Ban {name}", { name: account.name })}
        action={t("Ban")}
        danger
        onClose={close}
        onSubmit={(form) =>
          call("POST", "/bans", {
            account_id: account.id,
            reason: textOf(form, "reason"),
            minutes: Number(textOf(form, "minutes")) || null,
          })
        }
      >
        <Field label={t("Duration")}>{(a) => <Durations {...a} />}</Field>
        <Field label={t("Reason")} hint={t("Optional, shown to the person")}>
          {(a) => <input {...a} name="reason" maxLength={200} autoComplete="off" />}
        </Field>
      </Dialog>,
    );

  const remove = (account: Account) =>
    show(
      <Dialog
        title={t("Delete the account {name}?", { name: account.name })}
        action={t("Delete")}
        danger
        onClose={close}
        onSubmit={async () => {
          await call("DELETE", `/accounts/${account.id}`);
          reload();
        }}
      >
        <p>{t("Its permissions are lost, and others can then use the name.")}</p>
      </Dialog>,
    );

  const toggle = (account: Account) =>
    run(async () => {
      await call("PATCH", `/accounts/${account.id}`, { disabled: !account.disabled });
      reload();
    });

  return (
    <Page
      title={t("Accounts")}
      action={
        mayManage && (
          <button className="primary" onClick={create}>
            {t("New account")}
          </button>
        )
      }
    >
      {open}
      <ErrorNote>{error ?? groups.error}</ErrorNote>
      <Loaded from={accounts}>
        {(accounts) => {
          const wanted = filter.trim().toLowerCase();
          const shown = accounts
            .filter((a) => !a.bot && a.name.toLowerCase().includes(wanted))
            .sort((a, b) => a.name.localeCompare(b.name));
          const names = new Map(groups.data?.map((g) => [g.id, g.name]));
          return (
            <>
              <Field label={t("Filter")}>
                {(a) => (
                  <input {...a} type="search" value={filter}
                    onChange={(e) => setFilter(e.target.value)} />
                )}
              </Field>
              {shown.length === 0 && <p className="quiet">{t("No accounts match.")}</p>}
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
                    {shown.map((account) => (
                      <tr key={account.id}>
                        <th scope="row">{account.name}</th>
                        <td>{account.groups.map((id) => names.get(id)).join(", ")}</td>
                        <td>{account.disabled ? t("Disabled") : t("Active")}</td>
                        <td className="actions">
                          {mayGroup && (
                            <button onClick={() => changeGroups(account)}>{t("Change groups")}</button>
                          )}
                          {mayManage && (
                            <>
                              <button onClick={() => resetPassword(account)}>{t("Reset password")}</button>
                              <button disabled={busy} onClick={() => void toggle(account)}>
                                {account.disabled ? t("Enable") : t("Disable")}
                              </button>
                            </>
                          )}
                          {mayBan && account.id !== me.id && (
                            <button onClick={() => ban(account)}>{t("Ban")}</button>
                          )}
                          {mayManage && (
                            <button onClick={() => remove(account)}>{t("Delete")}</button>
                          )}
                        </td>
                      </tr>
                    ))}
                  </tbody>
                </table>
              </div>
            </>
          );
        }}
      </Loaded>
    </Page>
  );
}
