// What can be done with a channel, the same on the pages "Server" and "Channels".

import type { ReactNode } from "react";
import { call } from "../api";
import { subtree } from "../channels";
import { t } from "../i18n";
import { Dialog, NameField, textOf } from "../ui";
import { IconDialog } from "./channel_icon";

interface Place {
  id: number;
  name: string;
  parent_id: number | null;
  icon?: string | null;
}

/// Dialogs to change channels. `show` and `close` are those of `useDialog`.
export function channelDialogs(show: (dialog: ReactNode) => void, close: () => void, reload: () => void) {
  return {
    /// Without a parent on the top level.
    create: (parent?: Place) =>
      show(
        <Dialog
          title={parent ? t("New subchannel in {name}", { name: parent.name }) : t("New channel")}
          action={t("Create")}
          onClose={close}
          onSubmit={async (form) => {
            const name = textOf(form, "name").trim();
            await call("POST", "/channels", { name, parent_id: parent?.id ?? null });
            reload();
          }}
        >
          <NameField />
        </Dialog>,
      ),

    rename: (channel: Place) =>
      show(
        <Dialog
          title={t("Rename {name}", { name: channel.name })}
          action={t("Rename")}
          onClose={close}
          onSubmit={async (form) => {
            await call("PATCH", `/channels/${channel.id}`, { name: textOf(form, "name").trim() });
            reload();
          }}
        >
          <NameField value={channel.name} />
        </Dialog>,
      ),

    chooseIcon: (channel: Place) =>
      show(<IconDialog of={channel} path={`/channels/${channel.id}/icon`} onClose={close} onSaved={reload} />),

    /// The server never deletes the first of `all`, where people arrive.
    remove: (all: Place[], channel: Place) =>
      show(
        <Dialog
          title={t("Delete the channel {name}?", { name: channel.name })}
          action={t("Delete")}
          danger
          onClose={close}
          onSubmit={async () => {
            await call("DELETE", `/channels/${channel.id}`);
            reload();
          }}
        >
          <p>
            {subtree(all, channel.id).length > 1
              ? t("All its subchannels are deleted as well. People in them are moved to the first channel, and their permissions are lost.")
              : t("People in it are moved to the first channel. Its permissions are lost.")}
          </p>
        </Dialog>,
      ),
  };
}
