-- client_calendarfix: the event calendar (client_bottommenu) loses every window that crosses
-- New Year and paints next year's windows onto this year's pages.
--
-- client_bottommenu.getCalendarDays(startTimestamp, endTimestamp) loops startMonth..endMonth, so a
-- window that starts in December and ends in January (Christmas, Winterlight Solstice, New Year)
-- draws nothing, and a window that starts next year goes into eventSchedulerYears[1] (this year)
-- instead of [2] (next year). This mod replaces getCalendarDays with a day-by-day walk from start to
-- end: a day of this year goes into this year's calendar, a day of next year into next year's, any
-- other year is skipped.
--
-- eventSchedulerYears is a local of bottommenu.lua, so the replacement cannot read it. It does not
-- need to: reloadEventsSchedulerCalender builds both years with createCalendar(year) right before it
-- calls getCalendarDays, and this mod wraps createCalendar to keep each year's table.
--
-- The module is sandboxed, so its functions live in modules.client_bottommenu and its own calls look
-- them up there: replacing the two fields is enough. If the event list arrived before this mod loaded,
-- the calendar is built again (setEventsSchedulerCalender with the list the module already has).
--
-- Status from the in-client terminal (Ctrl+T): modules.client_calendarfix.status()

local bottommenu = nil
local originalCreateCalendar = nil
local originalGetCalendarDays = nil
local calendarsByYear = {}
local installEvent = nil
local installTries = 0
local INSTALL_RETRY_MS = 200
local INSTALL_MAX_TRIES = 100 -- 20 s: client_bottommenu is a load-later module of 'client'

local function createCalendar(year)
    local calendar = originalCreateCalendar(year)
    calendarsByYear[year] = calendar
    return calendar
end

-- noon of the day a timestamp falls on (noon: a DST change never moves it to another day)
local function dayNoon(timestamp)
    local date = os.date("*t", timestamp)
    return os.time({
        year = date.year,
        month = date.month,
        day = date.day,
        hour = 12
    })
end

local function getCalendarDays(startTimestamp, endTimestamp)
    local currentYear = tonumber(os.date("%Y", os.time()))
    local daysInRange = {}

    startTimestamp = tonumber(startTimestamp)
    endTimestamp = tonumber(endTimestamp)
    if not startTimestamp or not endTimestamp or endTimestamp < startTimestamp then
        return daysInRange
    end

    -- the calendar holds this year and next year only: walk no further than that
    local firstDay = os.time({
        year = currentYear,
        month = 1,
        day = 1,
        hour = 12
    })
    local lastDay = os.time({
        year = currentYear + 1,
        month = 12,
        day = 31,
        hour = 12
    })

    local day = math.max(dayNoon(startTimestamp), firstDay)
    local endDay = math.min(dayNoon(endTimestamp), lastDay)

    while day <= endDay do
        local date = os.date("*t", day)
        local calendar = nil
        if date.year == currentYear or date.year == (currentYear + 1) then
            calendar = calendarsByYear[date.year]
        end

        if calendar and calendar[date.month] and calendar[date.month][date.day] then
            table.insert(daysInRange, calendar[date.month][date.day])
        end

        day = os.time({
            year = date.year,
            month = date.month,
            day = date.day + 1,
            hour = 12
        })
    end

    return daysInRange
end

-- the event list client_bottommenu already has (nil = none yet), and whether we could look at all
local function getEventList()
    if not debug or not debug.getupvalue or not bottommenu.reloadEventsSchedulerCalender then
        return nil, false
    end

    local index = 1
    while true do
        local ok, name, value = pcall(debug.getupvalue, bottommenu.reloadEventsSchedulerCalender, index)
        if not ok or not name then
            return nil, false
        end
        if name == "eventSchedulerCalendar" then
            if type(value) == "table" and #value > 0 then
                return value, true
            end
            return nil, true
        end
        index = index + 1
    end
end

local function install()
    bottommenu = modules.client_bottommenu
    if not bottommenu or not bottommenu.getCalendarDays or not bottommenu.createCalendar then
        return false
    end
    if bottommenu.getCalendarDays == getCalendarDays then
        return true
    end

    originalCreateCalendar = bottommenu.createCalendar
    originalGetCalendarDays = bottommenu.getCalendarDays
    bottommenu.createCalendar = createCalendar
    bottommenu.getCalendarDays = getCalendarDays

    local eventList, known = getEventList()
    if eventList then
        -- built with the old function: build it again
        bottommenu.setEventsSchedulerCalender(eventList)
        g_logger.info("[calendarfix] installed, calendar rebuilt (" .. #eventList .. " events)")
    elseif not known and EnterGame and EnterGame.postEventScheduler and Services and Services.status then
        -- cannot tell whether the list already came: ask for it again
        EnterGame.postEventScheduler()
        g_logger.info("[calendarfix] installed, event list requested again")
    else
        g_logger.info("[calendarfix] installed before the event list arrived")
    end
    return true
end

local function tryInstall()
    installEvent = nil
    if install() then
        return
    end

    installTries = installTries + 1
    if installTries >= INSTALL_MAX_TRIES then
        g_logger.warning("[calendarfix] client_bottommenu not loaded, calendar fix not applied")
        return
    end
    installEvent = scheduleEvent(tryInstall, INSTALL_RETRY_MS)
end

function status()
    local installed = bottommenu ~= nil and bottommenu.getCalendarDays == getCalendarDays
    local years = {}
    for year in pairs(calendarsByYear) do
        table.insert(years, year)
    end
    table.sort(years)
    local text = "[calendarfix] installed=" .. tostring(installed) .. " years=" .. table.concat(years, ",")
    g_logger.info(text)
    return text
end

function init()
    installTries = 0
    tryInstall()
end

function terminate()
    if installEvent then
        removeEvent(installEvent)
        installEvent = nil
    end
    if bottommenu and bottommenu.getCalendarDays == getCalendarDays then
        bottommenu.getCalendarDays = originalGetCalendarDays
        bottommenu.createCalendar = originalCreateCalendar
    end
    bottommenu = nil
    calendarsByYear = {}
end
