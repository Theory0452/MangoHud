import {
  ButtonItem,
  DialogButton,
  Focusable,
  PanelSection,
  PanelSectionRow,
  SliderField,
  ToggleField,
  staticClasses,
} from "@decky/ui";
import { callable, definePlugin, toaster } from "@decky/api";
import { useEffect, useRef, useState } from "react";
import { FaCheck, FaWater } from "react-icons/fa";

type Status = { installed: boolean; running: boolean; enabled: boolean; game_mode: boolean };
type RGB = [number, number, number];
type Style = { color: RGB; opacity: number };

const getStatus = callable<[], Status>("get_status");
const setEnabled = callable<[enabled: boolean], Status>("set_enabled");
const recalibrate = callable<[], boolean>("recalibrate");
const getStyle = callable<[], Style>("get_style");
const setStyle = callable<[color: RGB | null, opacity: number | null], Style>("set_style");

// First one is the default (KineStop's teal); keep in sync with main.py.
const PRESETS: { name: string; color: RGB }[] = [
  { name: "Teal", color: [0, 144, 165] },
  { name: "Blue", color: [40, 110, 255] },
  { name: "Green", color: [40, 190, 90] },
  { name: "Yellow", color: [240, 200, 0] },
  { name: "Orange", color: [255, 130, 0] },
  { name: "Red", color: [230, 50, 50] },
  { name: "Purple", color: [160, 90, 255] },
  { name: "White", color: [235, 235, 235] },
];
const DEFAULT_OPACITY = 77;

const sameColor = (a: RGB, b: RGB) => a[0] === b[0] && a[1] === b[1] && a[2] === b[2];
const css = (c: RGB) => `rgb(${c[0]}, ${c[1]}, ${c[2]})`;

function LookSection() {
  const [style, setStyleState] = useState<Style | null>(null);
  const [failed, setFailed] = useState(false);
  const saveTimer = useRef<number | undefined>(undefined);

  useEffect(() => {
    getStyle()
      .then(setStyleState)
      .catch(() => setFailed(true));
    return () => window.clearTimeout(saveTimer.current);
  }, []);

  if (failed) {
    return (
      <PanelSection title="Look">
        <PanelSectionRow>
          <div style={{ fontSize: "12px", opacity: 0.7 }}>
            Couldn't load the colour settings. Restart Decky (or Game Mode)
            so it loads the updated plugin.
          </div>
        </PanelSectionRow>
      </PanelSection>
    );
  }
  if (!style) return null;

  const pickColor = async (color: RGB) => {
    setStyleState({ ...style, color });
    setStyleState(await setStyle(color, null));
  };

  // The slider fires continuously while dragging: update the label at
  // once, save shortly after it stops moving.
  const changeOpacity = (opacity: number) => {
    setStyleState({ ...style, opacity });
    window.clearTimeout(saveTimer.current);
    saveTimer.current = window.setTimeout(() => setStyle(null, opacity), 150);
  };

  const reset = async () => {
    window.clearTimeout(saveTimer.current);
    setStyleState(await setStyle(PRESETS[0].color, DEFAULT_OPACITY));
  };

  const current = PRESETS.find((p) => sameColor(p.color, style.color));

  return (
    <PanelSection title="Look">
      <PanelSectionRow>
        <div style={{ fontSize: "14px", marginBottom: "6px" }}>
          Colour: {current ? current.name : "Custom"}
        </div>
        <Focusable
          flow-children="right"
          style={{ display: "grid", gridTemplateColumns: "repeat(4, 1fr)", gap: "8px" }}
        >
          {PRESETS.map((p) => {
            const selected = sameColor(p.color, style.color);
            return (
              <DialogButton
                key={p.name}
                onClick={() => pickColor(p.color)}
                aria-label={p.name}
                style={{
                  minWidth: 0,
                  height: "36px",
                  padding: 0,
                  background: css(p.color),
                  border: selected ? "3px solid white" : "3px solid transparent",
                  display: "flex",
                  alignItems: "center",
                  justifyContent: "center",
                  color: p.name === "White" || p.name === "Yellow" ? "black" : "white",
                }}
              >
                {selected ? <FaCheck /> : null}
              </DialogButton>
            );
          })}
        </Focusable>
      </PanelSectionRow>
      <PanelSectionRow>
        <SliderField
          label="Opacity"
          value={style.opacity}
          min={10}
          max={100}
          step={5}
          showValue
          valueSuffix="%"
          onChange={changeOpacity}
        />
      </PanelSectionRow>
      <PanelSectionRow>
        <ButtonItem layout="below" onClick={reset}>
          Reset to default look
        </ButtonItem>
      </PanelSectionRow>
    </PanelSection>
  );
}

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
          title: "DeckLevel on",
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
      <PanelSection title="DeckLevel">
        <PanelSectionRow>
          <div>
            The overlay program is missing from the plugin folder. Reinstall
            the DeckLevel plugin.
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
        : !status.enabled
          ? "Off"
          : status.game_mode
            ? "Starting..."
            : "On - runs in Game Mode";

  return (
    <>
    <PanelSection title="DeckLevel">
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
    <LookSection />
    </>
  );
}

export default definePlugin(() => ({
  name: "DeckLevel",
  titleView: <div className={staticClasses.Title}>DeckLevel</div>,
  content: <Content />,
  icon: <FaWater />,
}));
