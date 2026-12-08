uint8 CLOCK_DOMAIN_UNKNOWN=0
uint8 CLOCK_DOMAIN_MONOTONIC=1
uint8 CLOCK_DOMAIN_ROS_SIM_TIME=2

uint64 motion_epoch
int64 stamp_ns
uint8 clock_domain
string source_id
geometry_msgs/Twist twist
