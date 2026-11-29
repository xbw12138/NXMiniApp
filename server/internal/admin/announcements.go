package admin

import (
	"net/http"
	"regexp"
	"strconv"
	"strings"

	"github.com/gin-gonic/gin"

	"nxminiapp/server/internal/api"
	"nxminiapp/server/internal/models"
)

// app 标识与日志上报保持一致：小写字母、数字、- 与 _。
var clientAppPattern = regexp.MustCompile(`^[a-z0-9][a-z0-9_-]{0,23}$`)

func announcementJSON(m *models.Announcement) gin.H {
	return gin.H{
		"id":         m.ID,
		"app":        m.App,
		"title":      m.Title,
		"body":       m.Body,
		"published":  m.Published,
		"created_at": m.CreatedAt,
		"updated_at": m.UpdatedAt,
	}
}

func listAnnouncements(e *api.Env) gin.HandlerFunc {
	return func(c *gin.Context) {
		q := e.DB.Model(&models.Announcement{})
		if app := strings.ToLower(strings.TrimSpace(c.Query("app"))); clientAppPattern.MatchString(app) {
			q = q.Where("app = ?", app)
		}
		rows := make([]models.Announcement, 0)
		q.Order("created_at DESC").Limit(200).Find(&rows)
		items := make([]gin.H, 0, len(rows))
		for i := range rows {
			items = append(items, announcementJSON(&rows[i]))
		}
		c.JSON(http.StatusOK, gin.H{"items": items})
	}
}

func createAnnouncement(e *api.Env) gin.HandlerFunc {
	return func(c *gin.Context) {
		var body struct {
			App       string `json:"app"`
			Title     string `json:"title"`
			Body      string `json:"body"`
			Published *bool  `json:"published"`
		}
		if err := c.ShouldBindJSON(&body); err != nil {
			api.Abort(c, http.StatusBadRequest, "请求体无效")
			return
		}
		title := strings.TrimSpace(body.Title)
		if title == "" {
			api.Abort(c, http.StatusBadRequest, "标题不能为空")
			return
		}
		app := strings.ToLower(strings.TrimSpace(body.App))
		if app == "" {
			app = "cloud"
		}
		if !clientAppPattern.MatchString(app) {
			api.Abort(c, http.StatusBadRequest, "应用标识无效")
			return
		}
		published := true
		if body.Published != nil {
			published = *body.Published
		}
		now := api.NowMS()
		row := models.Announcement{
			App:       app,
			Title:     title,
			Body:      body.Body,
			Published: published,
			CreatedAt: now,
			UpdatedAt: now,
		}
		if err := e.DB.Create(&row).Error; err != nil {
			api.Abort(c, http.StatusInternalServerError, "创建失败")
			return
		}
		c.JSON(http.StatusOK, announcementJSON(&row))
	}
}

func updateAnnouncement(e *api.Env) gin.HandlerFunc {
	return func(c *gin.Context) {
		id, err := strconv.ParseUint(c.Param("id"), 10, 64)
		if err != nil {
			api.Abort(c, http.StatusNotFound, "公告不存在")
			return
		}
		var body struct {
			Title     *string `json:"title"`
			Body      *string `json:"body"`
			Published *bool   `json:"published"`
		}
		if err := c.ShouldBindJSON(&body); err != nil {
			api.Abort(c, http.StatusBadRequest, "请求体无效")
			return
		}
		var row models.Announcement
		if err := e.DB.Where("id = ?", id).Take(&row).Error; err != nil {
			api.Abort(c, http.StatusNotFound, "公告不存在")
			return
		}
		updates := map[string]any{"updated_at": api.NowMS()}
		if body.Title != nil {
			title := strings.TrimSpace(*body.Title)
			if title == "" {
				api.Abort(c, http.StatusBadRequest, "标题不能为空")
				return
			}
			updates["title"] = title
		}
		if body.Body != nil {
			updates["body"] = *body.Body
		}
		if body.Published != nil {
			updates["published"] = *body.Published
		}
		e.DB.Model(&models.Announcement{}).Where("id = ?", id).Updates(updates)
		refetchAnnouncement(c, e, row.ID)
	}
}

func patchAnnouncementFlags(e *api.Env) gin.HandlerFunc {
	return func(c *gin.Context) {
		id, err := strconv.ParseUint(c.Param("id"), 10, 64)
		if err != nil {
			api.Abort(c, http.StatusNotFound, "公告不存在")
			return
		}
		var body struct {
			Published *bool `json:"published"`
		}
		if err := c.ShouldBindJSON(&body); err != nil {
			api.Abort(c, http.StatusBadRequest, "请求体无效")
			return
		}
		if body.Published == nil {
			api.Abort(c, http.StatusBadRequest, "缺少参数")
			return
		}
		e.DB.Model(&models.Announcement{}).Where("id = ?", id).
			Updates(map[string]any{"published": *body.Published, "updated_at": api.NowMS()})
		refetchAnnouncement(c, e, uint(id))
	}
}

func deleteAnnouncement(e *api.Env) gin.HandlerFunc {
	return func(c *gin.Context) {
		id, err := strconv.ParseUint(c.Param("id"), 10, 64)
		if err != nil {
			api.Abort(c, http.StatusNotFound, "公告不存在")
			return
		}
		e.DB.Where("id = ?", id).Delete(&models.Announcement{})
		c.JSON(http.StatusOK, gin.H{"deleted": id})
	}
}

func refetchAnnouncement(c *gin.Context, e *api.Env, id uint) {
	var row models.Announcement
	if err := e.DB.Where("id = ?", id).Take(&row).Error; err != nil {
		api.Abort(c, http.StatusNotFound, "公告不存在")
		return
	}
	c.JSON(http.StatusOK, announcementJSON(&row))
}
