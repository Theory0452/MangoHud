import {
  ButtonItem,
  PanelSection,
  PanelSectionRow,
  ToggleField,
  staticClasses,
} from "@decky/ui";
import { callable, definePlugin, toaster } from "@decky/api";
import { useEffect, useState } from "react";
import { FaWater } from "react-icons/fa";

type Status = { installed: boolean; running: boolean; enabled: boolean };

const getStatus = callable<[], Status>("get_status");
const setEnabled = callable<[enabled: boolean], Status>("set_enabled");
const recalibrate = callable<[], boolean>("recalibrate");

function Content() {
  const [status, setStatus] = useState<Status | null>(null);
  const [busy, setBusy] = useState(false);
  const [countdown, setCountdown] = useState(0);

  const refresh = async () => setStatus(await getStatus());

  useEffect(() => {
    refresh();
    const timer = setInterval(refresh, 3000);
    return () => clearInterval(timer);
  }, []);

  useEffect(() => {
    if (countdown <= 0) return;
    const t = setTimeout(() => setCountdown(countdown - 1), 1000);
    return () => clearTimeout(t);
  }, [countdown]);

  const onToggle = async (on: boolean) => {
    setBusy(true);
    try {
      setStatus(await setEnabled(on));
      if (on) {
        setCountdown(3);
        toaster.toast({
          title: "Horizon overlay on",
          body: "Hold the Deck in your playing position for 3 seconds",
        });
      }
    } finally {
      setBusy(false);
    }
  };

  const onRecalibrate = async () => {
    setBusy(true);
    try {
      if (await recalibrate()) {
        setCountdown(3);
        toaster.toast({
          title: "Recalibrating horizon",
          body: "Hold the Deck in your playing position for 3 seconds",
        });
      }
    } finally {
      setBusy(false);
    }
  };

  if (status && !status.installed) {
    return (
      <PanelSection title="Horizon">
        <PanelSectionRow>
          <div>
            The horizon overlay isn't installed. In desktop mode, run
            horizon/install.sh from the MangoHud repo.
          </div>
        </PanelSectionRow>
      </PanelSection>
    );
  }

  const statusText = !status
    ? "Checking..."
    : countdown > 0
      ? `Calibrating... hold still (${countdown})`
      : status.running
        ? "Running"
        : status.enabled
          ? "Starting..."
          : "Off";

  return (
    <PanelSection title="Horizon">
      <PanelSectionRow>
        <ToggleField
          label="Car-sickness horizon"
          description={statusText}
          checked={!!status?.enabled}
          disabled={!status || busy}
          onChange={onToggle}
        />
      </PanelSectionRow>
      <PanelSectionRow>
        <ButtonItem
          layout="below"
          disabled={!status?.running || busy || countdown > 0}
          onClick={onRecalibrate}
          description="Hold the Deck the way you're playing, then press. Takes 3 seconds."
        >
          Recalibrate level
        </ButtonItem>
      </PanelSectionRow>
      <PanelSectionRow>
        <div style={{ fontSize: "12px", opacity: 0.7 }}>
          Keep Steam's performance overlay off - only one of the two can show
          at a time.
        </div>
      </PanelSectionRow>
    </PanelSection>
  );
}

export default definePlugin(() => ({
  name: "Horizon",
  titleView: <div className={staticClasses.Title}>Horizon</div>,
  content: <Content />,
  icon: <FaWater />,
}));
