package admin

import (
	"net/http"
	"os"
	"path/filepath"
	"sort"
	"strings"

	"github.com/gin-gonic/gin"

	"nxminiapp/server/internal/api"
)

// deviceLogFile 是设备日志列表里的一项。
type deviceLogFile struct {
	ID        string `json:"id"`
	Device    string `json:"device"`
	App       string `json:"app"`
	Name      string `json:"name"`
	Size      int64  `json:"size"`
	UpdatedAt int64  `json:"updated_at"`
}

// resolveDeviceLog 把 "device/app/name"（或旧版 "device/name"）形式的 id 解析成
// 磁盘路径，拒绝路径穿越。
func resolveDeviceLog(root, id string) (string, bool) {
	parts := strings.Split(strings.Trim(id, "/"), "/")
	if len(parts) != 2 && len(parts) != 3 {
		return "", false
	}
	for _, part := range parts {
		if part == "" || part == "." || part == ".." ||
			strings.Contains(part, "\\") {
			return "", false
		}
	}
	return filepath.Join(append([]string{root}, parts...)...), true
}

func listDeviceLogs(e *api.Env) gin.HandlerFunc {
	return func(c *gin.Context) {
		root := e.Cfg.DeviceLogsDir()
		// 设备 ID、来源应用与文件名都支持筛选，便于从大量真机日志里定位。
		deviceFilter := strings.TrimSpace(c.Query("device"))
		appFilter := strings.ToLower(strings.TrimSpace(c.Query("app")))
		nameFilter := strings.ToLower(strings.TrimSpace(c.Query("q")))
		page := api.PositiveInt(c.Query("page"), 1)
		pageSize := api.PositiveInt(c.Query("page_size"), 20)
		if pageSize > 100 {
			pageSize = 100
		}

		items := make([]deviceLogFile, 0)
		apps := make(map[string]struct{})
		devices, _ := os.ReadDir(root)
		for _, device := range devices {
			if !device.IsDir() {
				continue
			}
			if deviceFilter != "" && device.Name() != deviceFilter {
				continue
			}
			devicePath := filepath.Join(root, device.Name())
			entries, err := os.ReadDir(devicePath)
			if err != nil {
				continue
			}
			for _, entry := range entries {
				// 新版按 <device>/<app>/ 存放；旧版日志直接放在设备目录下，
				// 归到小程序容器。
				app := api.DeviceLogAppMiniapp
				dir := devicePath
				files := []os.DirEntry{entry}
				idPrefix := device.Name()
				if entry.IsDir() {
					app = strings.ToLower(entry.Name())
					dir = filepath.Join(devicePath, entry.Name())
					sub, err := os.ReadDir(dir)
					if err != nil {
						continue
					}
					files = sub
					idPrefix = device.Name() + "/" + entry.Name()
				}
				apps[app] = struct{}{}
				if appFilter != "" && app != appFilter {
					continue
				}
				for _, f := range files {
					if f.IsDir() {
						continue
					}
					if nameFilter != "" &&
						!strings.Contains(strings.ToLower(f.Name()), nameFilter) &&
						!strings.Contains(strings.ToLower(device.Name()), nameFilter) {
						continue
					}
					info, err := f.Info()
					if err != nil {
						continue
					}
					items = append(items, deviceLogFile{
						ID:        idPrefix + "/" + f.Name(),
						Device:    device.Name(),
						App:       app,
						Name:      f.Name(),
						Size:      info.Size(),
						UpdatedAt: info.ModTime().UnixMilli(),
					})
				}
			}
		}
		sort.Slice(items, func(i, j int) bool { return items[i].UpdatedAt > items[j].UpdatedAt })
		total := len(items)
		start := (page - 1) * pageSize
		if start > total {
			start = total
		}
		end := start + pageSize
		if end > total {
			end = total
		}
		appList := make([]string, 0, len(apps))
		for app := range apps {
			appList = append(appList, app)
		}
		sort.Strings(appList)
		c.JSON(http.StatusOK, gin.H{
			"items":     items[start:end],
			"apps":      appList,
			"total":     total,
			"page":      page,
			"page_size": pageSize,
		})
	}
}

func getDeviceLog(e *api.Env) gin.HandlerFunc {
	return func(c *gin.Context) {
		path, ok := resolveDeviceLog(e.Cfg.DeviceLogsDir(), c.Query("id"))
		if !ok {
			api.Abort(c, http.StatusBadRequest, "日志标识无效")
			return
		}
		data, err := os.ReadFile(path)
		if err != nil {
			api.Abort(c, http.StatusNotFound, "日志不存在")
			return
		}
		// 只回传末尾 512KB，避免超长日志把后台页面拖死。
		const maxBytes = 512 << 10
		truncated := false
		if len(data) > maxBytes {
			data = data[len(data)-maxBytes:]
			truncated = true
		}
		c.JSON(http.StatusOK, gin.H{"content": string(data), "truncated": truncated})
	}
}

func deleteDeviceLog(e *api.Env) gin.HandlerFunc {
	return func(c *gin.Context) {
		path, ok := resolveDeviceLog(e.Cfg.DeviceLogsDir(), c.Query("id"))
		if !ok {
			api.Abort(c, http.StatusBadRequest, "日志标识无效")
			return
		}
		if err := os.Remove(path); err != nil {
			api.Abort(c, http.StatusNotFound, "日志不存在")
			return
		}
		c.JSON(http.StatusOK, gin.H{"ok": true})
	}
}
