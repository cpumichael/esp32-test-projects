#pragma once

// Start the HTTP server: GET / (viewer page), GET /screenshot.bmp (current screen) and
// GET /api/stats (CPU, heap and task statistics from sysstats, as JSON).
void web_start(void);
