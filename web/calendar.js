// Represent a civil day at UTC midnight, including years 1–99. Only "today"
// comes from the user's local clock; moving between days must not cross a DST gap.
function calendarDate(year, monthIndex, day) {
  const date = new Date(0);
  date.setUTCFullYear(year, monthIndex, day);
  return date;
}

function caseToday() {
  const now = new Date();
  return calendarDate(now.getFullYear(), now.getMonth(), now.getDate());
}

function parseCaseDate(text) {
  const match = /^(\d{1,4})-(\d{1,2})-(\d{1,2})$/.exec(text.trim());
  if (!match) return null;
  const [year, month, day] = match.slice(1).map(Number);
  const date = calendarDate(year, month - 1, day);
  if (!year || date.getUTCFullYear() !== year || date.getUTCMonth() !== month - 1 || date.getUTCDate() !== day) return null;
  return date;
}

function initCaseCalendar() {
  const get = (id) => document.getElementById(id);
  const panel = get("caseCalendar"), days = get("calendarDays");
  const yearField = get("calendarYear"), monthField = get("calendarMonth");
  const assign = get("assignInput"), judge = get("judgeInput");
  for (let month = 1; month <= 12; month++) monthField.add(new Option(`${month}月`, month));

  const lunar = new Intl.DateTimeFormat("zh-CN-u-ca-chinese", {
    month: "long", day: "numeric", numberingSystem: "latn", timeZone: "UTC",
  });
  const hasLunar = lunar.resolvedOptions().calendar === "chinese";
  const lunarDays = ("初一 初二 初三 初四 初五 初六 初七 初八 初九 初十 十一 十二 十三 十四 十五 " +
    "十六 十七 十八 十九 二十 廿一 廿二 廿三 廿四 廿五 廿六 廿七 廿八 廿九 三十").split(" ");
  const festivals = { "01-01": "元旦", "05-01": "劳动节", "10-01": "国庆节", "12-25": "圣诞节",
    "正月初一": "春节", "正月十五": "元宵节", "五月初五": "端午节", "八月十五": "中秋节" };
  const weekdays = "日一二三四五六";
  const isoDay = (date) => date.toISOString().slice(0, 10);
  function lunarLabel(date) {
    if (!hasLunar) return { full: "", short: "" };
    const parts = lunar.formatToParts(date);
    const month = parts.find((p) => p.type === "month").value.replace("十一月", "冬月").replace("十二月", "腊月");
    const day = Number(parts.find((p) => p.type === "day").value);
    const name = lunarDays[day - 1];
    return { full: month + name, short: day === 1 ? month : name };
  }

  let input, opener, cursor, today, earliest, latest;
  const allowed = (date) => date >= earliest && date <= latest;
  const clamp = (date) => date < earliest ? earliest : date > latest ? latest : date;
  const focusDay = () => days.querySelector('[tabindex="0"]').focus({ preventScroll: true });

  function render() {
    const year = cursor.getUTCFullYear(), month = cursor.getUTCMonth();
    const first = calendarDate(year, month, 1);
    const mondayOffset = (first.getUTCDay() + 6) % 7;
    const selected = parseCaseDate(input.value);
    get("calendarSummary").textContent = `${month + 1}月${cursor.getUTCDate()}日，星期${weekdays[cursor.getUTCDay()]}`;
    get("calendarLunar").textContent = lunarLabel(cursor).full;
    yearField.value = year;
    monthField.value = month + 1;
    for (const option of monthField.options) {
      option.disabled = calendarDate(year, Number(option.value) - 1, 1) > latest ||
        calendarDate(year, Number(option.value), 0) < earliest;
    }
    get("calendarPrev").disabled = first <= earliest;
    get("calendarNext").disabled = calendarDate(year, month + 1, 1) > latest;
    get("calendarToday").disabled = !allowed(today);

    const cells = document.createDocumentFragment();
    for (let i = 0; i < 42; i++) {
      const date = calendarDate(year, month, 1 - mondayOffset + i);
      const key = isoDay(date), label = lunarLabel(date);
      const festival = festivals[key.slice(5)] || festivals[label.full];
      const button = document.createElement("button");
      button.type = "button";
      button.dataset.date = key;
      button.disabled = !allowed(date);
      button.tabIndex = +date === +cursor ? 0 : -1;
      button.classList.toggle("adjacent", date.getUTCMonth() !== month);
      button.setAttribute("aria-pressed", String(selected !== null && +selected === +date));
      if (+date === +today) button.setAttribute("aria-current", "date");
      button.setAttribute("aria-label", `${key} 星期${weekdays[date.getUTCDay()]} ${label.full} ${festival || ""}`.trim());
      button.textContent = date.getUTCDate();
      const caption = document.createElement("small");
      caption.textContent = festival || label.short;
      button.appendChild(caption);
      cells.appendChild(button);
    }
    days.replaceChildren(cells);
  }

  function place() {
    if (panel.hidden) return;
    const viewport = window.visualViewport;
    const left = (viewport?.offsetLeft || 0) + 8, top = (viewport?.offsetTop || 0) + 8;
    const right = left + (viewport?.width || document.documentElement.clientWidth) - 16;
    const bottom = top + (viewport?.height || window.innerHeight) - 16;
    panel.style.maxWidth = `${right - left}px`;
    panel.style.maxHeight = `${bottom - top}px`;
    const anchor = input.getBoundingClientRect(), box = panel.getBoundingClientRect();
    panel.style.left = `${Math.max(left, Math.min(anchor.left, right - box.width))}px`;
    const y = anchor.bottom + 5 + box.height <= bottom ? anchor.bottom + 5 : anchor.top - box.height - 5;
    panel.style.top = `${Math.max(top, Math.min(y, bottom - box.height))}px`;
  }

  function expanded(value) {
    input.setAttribute("aria-expanded", value);
    input.nextElementSibling.setAttribute("aria-expanded", value);
  }
  function close(restoreFocus = false) {
    if (panel.hidden) return;
    panel.hidden = true;
    expanded("false");
    if (restoreFocus) opener.focus({ preventScroll: true });
  }
  function open(field, trigger, moveFocus) {
    close();
    input = field;
    opener = trigger;
    today = caseToday();
    earliest = calendarDate(1, 0, 1);
    latest = today;
    const other = parseCaseDate((field === assign ? judge : assign).value);
    if (other && other <= today) {
      if (field === assign) latest = other;
      else earliest = other;
    }
    cursor = clamp(parseCaseDate(field.value) || other || today);
    get("calendarTitle").textContent = `选择${field.labels[0].textContent}`;
    yearField.min = earliest.getUTCFullYear();
    yearField.max = latest.getUTCFullYear();
    render();
    panel.hidden = false;
    expanded("true");
    place();
    if (moveFocus) focusDay();
  }
  function choose(date) {
    input.value = date ? isoDay(date) : "";
    close(true);
    input.dispatchEvent(new Event("input", { bubbles: true }));
    input.dispatchEvent(new Event("change", { bubbles: true }));
  }
  function showMonth(year, month) {
    const lastDay = calendarDate(year, month + 1, 0).getUTCDate();
    cursor = clamp(calendarDate(year, month, Math.min(cursor.getUTCDate(), lastDay)));
    render();
  }
  get("calendarPrev").onclick = () => showMonth(cursor.getUTCFullYear(), cursor.getUTCMonth() - 1);
  get("calendarNext").onclick = () => showMonth(cursor.getUTCFullYear(), cursor.getUTCMonth() + 1);
  yearField.onchange = () => {
    const year = yearField.valueAsNumber;
    if (Number.isInteger(year)) showMonth(Math.max(+yearField.min, Math.min(year, +yearField.max)), cursor.getUTCMonth());
    else render();
  };
  monthField.onchange = () => showMonth(cursor.getUTCFullYear(), Number(monthField.value) - 1);
  days.onclick = (event) => {
    const button = event.target.closest("button");
    if (button && !button.disabled) choose(parseCaseDate(button.dataset.date));
  };
  days.onkeydown = (event) => {
    const offsets = { ArrowLeft: -1, ArrowRight: 1, ArrowUp: -7, ArrowDown: 7 };
    if (Object.hasOwn(offsets, event.key)) {
      cursor = clamp(calendarDate(cursor.getUTCFullYear(), cursor.getUTCMonth(), cursor.getUTCDate() + offsets[event.key]));
      render();
    } else if (event.key === "PageUp" || event.key === "PageDown") {
      showMonth(cursor.getUTCFullYear(), cursor.getUTCMonth() + (event.key === "PageUp" ? -1 : 1));
    } else return;
    event.preventDefault();
    focusDay();
  };
  get("calendarToday").onclick = () => choose(today);
  get("calendarClear").onclick = () => choose(null);
  get("calendarClose").onclick = () => close(true);
  for (const field of [assign, judge]) {
    const button = field.nextElementSibling;
    field.addEventListener("click", (event) => {
      const touch = event.pointerType === "touch";
      // Returning to the icon after a tap keeps the on-screen keyboard closed.
      open(field, touch ? button : field, touch);
    });
    field.addEventListener("keydown", (event) => {
      if (event.key !== "ArrowDown") return;
      event.preventDefault();
      open(field, field, true);
    });
    field.addEventListener("input", () => close());
    button.onclick = () => {
      if (!panel.hidden && input === field) close(true);
      else open(field, button, true);
    };
  }
  function dismissOutside(event) {
    if (!panel.hidden && !panel.contains(event.target) && !input.parentElement.contains(event.target)) close();
  }
  document.addEventListener("pointerdown", dismissOutside);
  document.addEventListener("focusin", dismissOutside);
  document.addEventListener("keydown", (event) => {
    if (!panel.hidden && event.key === "Escape") {
      event.preventDefault();
      close(true);
    }
  });
  window.addEventListener("scroll", place, true);
  window.addEventListener("resize", place);
  window.visualViewport?.addEventListener("resize", place);
  window.visualViewport?.addEventListener("scroll", place);
  return close;
}
