# client_calendarfix

Fixes CrystalOTC's (and OTClient Redemption's) event calendar for windows that cross New Year:
`client_bottommenu.getCalendarDays` draws nothing for a window from December into January
(Christmas, Winterlight Solstice, New Year) and puts a window that starts next year on this year's
pages. The mod replaces that one function (plus a wrapper on `createCalendar`, to reach the year
tables) with a day-by-day walk; the client's own files stay untouched.

**Install:** copy this folder into the client's `mods` folder (`<client>\mods\client_calendarfix\`)
and restart the client. It autoloads (priority 1000), waits for `client_bottommenu`, and rebuilds the
calendar if the event list came first. Check it in the terminal (Ctrl+T):
`modules.client_calendarfix.status()`. The portable package (`New-LocalPackage.ps1 -Portable`)
copies it into the bundled client by itself.
