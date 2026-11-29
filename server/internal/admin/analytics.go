package admin

import (
	"net/http"
	"strings"
	"time"

	"github.com/gin-gonic/gin"
	"gorm.io/gorm"

	"nxminiapp/server/internal/api"
	"nxminiapp/server/internal/models"
)

// getAnalytics 返回按天聚合的 PV / UV：opens 为启动次数（PV），
// views 为全部事件（启动 + 页面切换），uv 为当天独立设备数。
func getAnalytics(e *api.Env) gin.HandlerFunc {
	return func(c *gin.Context) {
		app := strings.ToLower(strings.TrimSpace(c.Query("app")))
		if !clientAppPattern.MatchString(app) {
			app = ""
		}
		days := api.PositiveInt(c.Query("days"), 14)
		if days > 90 {
			days = 90
		}

		now := time.Now()
		today := time.Date(now.Year(), now.Month(), now.Day(), 0, 0, 0, 0, now.Location())
		list := make([]gin.H, 0, days)
		for i := days - 1; i >= 0; i-- {
			start := today.AddDate(0, 0, -i)
			end := start.AddDate(0, 0, 1)
			var opens, views, uv int64
			eventQuery(e, app, start, end).Where("event = ?", "open").Count(&opens)
			eventQuery(e, app, start, end).Count(&views)
			eventQuery(e, app, start, end).Distinct("device_id").Count(&uv)
			list = append(list, gin.H{
				"date":  start.Format("2006-01-02"),
				"opens": opens,
				"views": views,
				"uv":    uv,
			})
		}

		var totalOpens, totalViews, totalUV int64
		all := func() *gorm.DB {
			q := e.DB.Model(&models.VisitEvent{})
			if app != "" {
				q = q.Where("app = ?", app)
			}
			return q
		}
		all().Where("event = ?", "open").Count(&totalOpens)
		all().Count(&totalViews)
		all().Distinct("device_id").Count(&totalUV)

		c.JSON(http.StatusOK, gin.H{
			"app": app,
			"days": list,
			"totals": gin.H{
				"opens": totalOpens,
				"views": totalViews,
				"uv":    totalUV,
			},
		})
	}
}

func eventQuery(e *api.Env, app string, start, end time.Time) *gorm.DB {
	q := e.DB.Model(&models.VisitEvent{}).
		Where("created_at >= ? AND created_at < ?", start.UnixMilli(), end.UnixMilli())
	if app != "" {
		q = q.Where("app = ?", app)
	}
	return q
}
