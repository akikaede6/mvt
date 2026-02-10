FROM mcr.microsoft.com/azurelinux/base/nginx:1.25

COPY nginx.conf /etc/nginx/nginx.conf.default
COPY index.html /usr/share/nginx/html/index.html
COPY admin.html /usr/share/nginx/html/admin.html
COPY app.js /usr/share/nginx/html/app.js
COPY admin.js /usr/share/nginx/html/admin.js
COPY style.css /usr/share/nginx/html/style.css
