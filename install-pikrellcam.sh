#!/bin/bash

PGM=`basename $0`

if [ `id -u` == 0 ]
then
    echo -e "$PGM should not be run as root.\n"
    exit 1
fi

bad_install()
	{
	echo "Cannot find $1 in $PWD"
	echo "Are you running $PGM in the install directory?"
	exit 1
	}

# This version runs on Raspberry Pi OS trixie (Debian 13) and later: libcamera,
# the V4L2 encoders and a patched bcm2835-codec module for the motion vectors.
# The MMAL version for the legacy camera stack (Buster and older) is upstream:
# https://github.com/billw2/pikrellcam
V=`cat /etc/debian_version`
DEB_VERSION="${V%%.*}"
if ! [ "$DEB_VERSION" -ge 13 ] 2>/dev/null
then
	echo "This PiKrellCam needs Raspberry Pi OS trixie (Debian 13) or later,"
	echo "this system is Debian $V. For the legacy camera stack (Buster) use"
	echo "    https://github.com/billw2/pikrellcam"
	exit 1
fi

if [ ! -f $PWD/src/Makefile ]
then
	bad_install "src/Makefile"
fi

if [ ! -d $PWD/www ]
then
	bad_install "directory www"
fi

sudo chown :www-data $PWD/www
sudo chmod 775 $PWD/www

if [ ! -d media ]
then
	mkdir media media/archive media/videos media/thumbs media/stills
	sudo chown :www-data media media/archive media/videos media/thumbs media/stills
	sudo chmod 775 media media/archive media/videos media/thumbs media/stills
fi

if [ ! -h www/media ]
then
	ln -s $PWD/media www/media
fi

if [ ! -h www/archive ]
then
	ln -s $PWD/media/archive www/archive
fi

echo ""
echo "Set the port for the nginx web server."
echo "If you already have a web server configuration using the default"
echo "port 80, you should enter an alternate port for PiKrellCam."
echo "Otherwise you can use the default port 80 or an alternate as you wish."
echo "The port number will be set in: /etc/nginx.sites-available/pikrellcam."
echo -n "Enter web server port: "
read resp
if [ "$resp" == "" ]
then
	PORT=80
else
	PORT=$resp
fi

echo ""
echo "Motion detection needs the motion vectors of the H.264 encoder, which only"
echo "the patched bcm2835-codec kernel module gives (kernel/, built with DKMS, so"
echo "kernel updates rebuild it). Without it PiKrellCam runs without motion."
echo -n "Install the patched bcm2835-codec module? (yes/no, default yes): "
read resp
if [ "$resp" == "n" ] || [ "$resp" == "no" ]
then
	CODEC_MODULE=no
else
	CODEC_MODULE=yes
fi

echo ""
echo "For auto starting at boot, a systemd service (pikrellcam.service) is installed."
echo "If you don't start at boot, PiKrellCam can always be started and stopped"
echo "from the web page."
echo -n "Do you want PiKrellCam to be auto started at boot? (yes/no): "
read resp
if [ "$resp" == "y" ] || [ "$resp" == "yes" ]
then
	AUTOSTART=yes
else
	AUTOSTART=no
fi


HTPASSWD=www/.htpasswd
PASSWORD=""

echo ""
if [ -f $HTPASSWD ]
then
	echo "A web password is already set."
	echo -n "Do you want to change the password (yes/no)? "
	read resp
	if [ "$resp" == "y" ] || [ "$resp" == "yes" ]
	then
		SET_PASSWORD=yes
		rm -f $HTPASSWD
	else
		SET_PASSWORD=no
	fi
else
	SET_PASSWORD=yes
fi

if [ "$SET_PASSWORD" == "yes" ]
then
	echo "Enter a password for a web page login for user: $USER"
	echo "Enter a blank entry if you do not want the password login."
	echo -n "Enter password: "
	read PASSWORD
fi




echo ""
echo "Starting PiKrellCam install..."

# =============== apt install needed packages ===============
#
# ffmpeg makes the mp4 files (Debian 13 has no gpac/MP4Box); libcamera-dev and
# libjpeg62-turbo-dev to build pikrellcam; php-fpm is Debian's PHP (8.4 on trixie).
PACKAGE_LIST=""
for PACKAGE in ffmpeg build-essential pkg-config libcamera-dev libjpeg62-turbo-dev \
	php-fpm php-common nginx bc sshpass mpack imagemagick apache2-utils \
	libasound2-dev libmp3lame-dev
do
	if ! dpkg -s $PACKAGE 2>/dev/null | grep Status | grep -q installed
	then
		PACKAGE_LIST="$PACKAGE_LIST $PACKAGE"
	fi
done

if [ "$PACKAGE_LIST" != "" ]
then
	echo "Installing packages: $PACKAGE_LIST"
	echo "Running: apt-get update"
	sudo apt-get update
	sudo apt-get install -y --no-install-recommends $PACKAGE_LIST
else
	echo "No packages need to be installed."
fi


# =============== build pikrellcam ===============
#
echo "Building pikrellcam (make -C src)..."
if ! make -C src
then
	echo "Building pikrellcam failed."
	exit 1
fi

# =============== the patched bcm2835-codec module ===============
#
# DKMS rebuilds it for every new kernel, so it needs the headers of the kernel
# flavour (linux-headers-rpi-v6 on a Pi Zero / 1, -v7, -v7l, -v8, -2712 ...),
# which apt then keeps up to date with the kernel.
if [ "$CODEC_MODULE" == "yes" ]
then
	KREL=`uname -r`
	FLAVOUR=${KREL##*+rpt-}
	echo "Installing the patched bcm2835-codec module (kernel $KREL)..."
	sudo apt-get install -y --no-install-recommends dkms v4l-utils linux-headers-$FLAVOUR
	sudo apt-get install -y --no-install-recommends linux-headers-$KREL 2>/dev/null
	if [ ! -d /lib/modules/$KREL/build ]
	then
		echo "No kernel headers for the running kernel $KREL (a newer kernel was"
		echo "installed?): reboot and run this script again for the module."
	else
		# nothing may hold the encoder while the module is swapped
		sudo systemctl stop pikrellcam.service 2>/dev/null
		pkill -x pikrellcam && sleep 3
	fi
	if [ -d /lib/modules/$KREL/build ] && ! sudo kernel/install.sh
	then
		echo "The bcm2835-codec module was not installed: motion detection is off."
	fi
fi

if [ ! -h /usr/local/bin/pikrellcam ]
then
    echo "Making /usr/local/bin/pikrellcam link."
	sudo rm -f /usr/local/bin/pikrellcam
    sudo ln -s $PWD/pikrellcam /usr/local/bin/pikrellcam
else
    CURRENT_BIN=`realpath /usr/local/bin/pikrellcam`
    if [ "$CURRENT_BIN" != "$PWD/pikrellcam" ]
    then
    echo "Replacing /usr/local/bin/pikrellcam link"
        sudo rm /usr/local/bin/pikrellcam
        sudo ln -s $PWD/pikrellcam /usr/local/bin/pikrellcam
    fi
fi


# =============== create initial ~/.pikrellcam configs ===============
#
./pikrellcam -quit

if [ "$USER" == "pi" ]
then
	rm -f www/user.php
else
	printf "<?php
    \$e_user = "$USER";
?>
" > www/user.php
fi

# =============== set install_dir in pikrellcam.conf ===============
#
PIKRELLCAM_CONF=$HOME/.pikrellcam/pikrellcam.conf
if [ ! -f $PIKRELLCAM_CONF ]
then
	echo "Unexpected failure to create config file $HOME/.pikrellcam/pikrellcam.conf"
	exit 1
fi

if ! grep -q "install_dir $PWD" $PIKRELLCAM_CONF
then
	echo "Setting install_dir config line in $PIKRELLCAM_CONF:"
	echo "install_dir $PWD"
	sed -i  "/install_dir/c\install_dir $PWD" $PIKRELLCAM_CONF
fi


# =============== pikrellcam autostart: systemd service ===============
#
# Older installs started pikrellcam from /etc/rc.local: that line goes.
if [ -f /etc/rc.local ] && grep -q pikrellcam /etc/rc.local
then
	echo "Removing the pikrellcam line from /etc/rc.local (now pikrellcam.service)."
	sudo sed -i "/pikrellcam/d" /etc/rc.local
fi

SERVICE=/etc/systemd/system/pikrellcam.service
if [ "$AUTOSTART" == "yes" ]
then
	echo "Installing $SERVICE (pikrellcam started at boot)"
	printf "[Unit]
Description=PiKrellCam
After=network-online.target

[Service]
User=$USER
ExecStartPre=/bin/sleep 5
ExecStart=$PWD/pikrellcam
Restart=no

[Install]
WantedBy=multi-user.target
" | sudo tee $SERVICE > /dev/null
	sudo systemctl daemon-reload
	sudo systemctl enable pikrellcam.service
elif [ -f $SERVICE ]
then
	echo "Removing $SERVICE"
	sudo systemctl disable pikrellcam.service
	sudo rm -f $SERVICE
	sudo systemctl daemon-reload
fi


# ===== sudoers permission for www-data to run pikrellcam as pi ======
#
CMD=$PWD/pikrellcam
if ! grep -q "$CMD" /etc/sudoers.d/pikrellcam 2>/dev/null
then
	echo "Adding to /etc/sudoers.d: www-data permission to run pikrellcam as user pi:"
	cp etc/pikrellcam.sudoers /tmp/pikrellcam.sudoers.tmp
	sed -i "s|pikrellcam|$CMD|" /tmp/pikrellcam.sudoers.tmp
	sed -i "s/USER/$USER/" /tmp/pikrellcam.sudoers.tmp
	sudo chown root:root /tmp/pikrellcam.sudoers.tmp
	sudo chmod 440 /tmp/pikrellcam.sudoers.tmp
	sudo mv /tmp/pikrellcam.sudoers.tmp /etc/sudoers.d/pikrellcam
#	sudo cat /etc/sudoers.d/pikrellcam
fi

# =============== Setup Password  ===============
#
OLD_SESSION_PATH=www/session
if [ -d $OLD_SESSION_PATH ]
then
	sudo rm -rf $OLD_SESSION_PATH
fi

OLD_PASSWORD=www/password.php
if [ -f $OLD_PASSWORD ]
then
	rm -f $OLD_PASSWORD
fi

if [ "$PASSWORD" != "" ]
then
	htpasswd -bc $HTPASSWD $USER $PASSWORD
fi
# nginx (www-data) reads the password file, PHP reads and writes
# config-user.php: with a restored or copied www/ they may have lost that.
if [ -f $HTPASSWD ]
then
	sudo chown $USER:www-data $HTPASSWD
	sudo chmod 640 $HTPASSWD
fi
if [ -f www/config-user.php ]
then
	sudo chown $USER:www-data www/config-user.php
	sudo chmod 664 www/config-user.php
fi


# =============== nginx install ===============
#
# Logging can eat many tens of megabytes of SD card space per day
# with the mjpeg.jpg streaming
#
if ! grep -q "access_log off" /etc/nginx/nginx.conf
then
	echo "Turning off nginx access_log."
	sudo sed -i  '/access_log/c\	access_log off;' /etc/nginx/nginx.conf
fi

NGINX_SITE=etc/nginx-jessie-site-default

echo "Installing /etc/nginx/sites-available/pikrellcam"
echo "    nginx web server port: $PORT"
echo "    nginx web server root: $PWD/www"
sudo cp $NGINX_SITE /etc/nginx/sites-available/pikrellcam
sudo sed -i "s|PIKRELLCAM_WWW|$PWD/www|; \
			s/PORT/$PORT/" \
			/etc/nginx/sites-available/pikrellcam

# The socket of the distribution's PHP (php-fpm depends on php8.4-fpm on trixie)
PHP_FPM=`dpkg-query -W -f='${Depends}' php-fpm 2>/dev/null | grep -o 'php[0-9.]*-fpm' | head -1`
PHP_FPM=${PHP_FPM:-php8.4-fpm}
sudo sed -i "s|/var/run/php5-fpm.sock|/run/php/$PHP_FPM.sock|" /etc/nginx/sites-available/pikrellcam

NGINX_SITE=/etc/nginx/sites-available/pikrellcam

if [ "$PORT" == "80" ]
then
	NGINX_LINK=/etc/nginx/sites-enabled/default
	CURRENT_SITE=`realpath $NGINX_LINK`
	if [ "$CURRENT_SITE" != "$NGINX_SITE" ]
	then
		echo "Changing $NGINX_LINK link to pikrellcam"
		sudo rm -f $NGINX_LINK
		sudo ln -s $NGINX_SITE $NGINX_LINK
	fi
else
	NGINX_LINK=/etc/nginx/sites-enabled/pikrellcam
fi

if [ ! -h $NGINX_LINK 2>/dev/null ]
then
	echo "Adding $NGINX_LINK link to sites-available/pikrellcam."
	sudo ln -s $NGINX_SITE $NGINX_LINK
fi

if [ ! -f $HTPASSWD ]
then
	echo "A password for the web page is not set."
	sudo sed -i 's/auth_basic/\# auth_basic/' $NGINX_SITE
fi

sudo service nginx restart


# =============== Setup FIFO  ===============
#
fifo=$PWD/www/FIFO

if [ ! -p "$fifo" ]
then
	rm -f $fifo
	mkfifo $fifo
fi
sudo chown $USER:www-data $fifo
sudo chmod 664 $fifo



# =============== copy scripts-dist into scripts  ===============
#
if [ ! -d scripts ]
then
	mkdir scripts
fi

cd scripts-dist

for script in *
do
	if [ ! -f ../scripts/$script ] && [ "${script:0:1}" != "_" ]
	then
		cp $script ../scripts 
	fi
done

echo ""
echo "Install finished."
echo "This install script does not automatically start pikrellcam."
echo "To start pikrellcam, open a browser page to:"
if [ "$PORT" == "80" ]
then
	echo "    http://your_pi"
else
	echo "    http://your_pi:$PORT"
fi
echo "and click on the \"System\" panel and then the \"Start PiKrellCam\" button."
echo "PiKrellCam can also be run from a Pi terminal for testing purposes."
if [ "$AUTOSTART" == "yes" ]
then
	echo "Automatic pikrellcam starting at boot is enabled."
fi
echo ""
